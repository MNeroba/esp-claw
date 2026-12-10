/**
 * Client-side folder export as a POSIX pax/ustar TAR.
 *
 * The exporter is deliberately strict: a folder is only published as a Blob
 * after the whole tree has been listed, every listing page has been proven
 * complete, every archive name has been proven unambiguous, and every file
 * body has matched the size reported by the listing. Any cap or damaged entry
 * aborts the export with a FolderArchiveError instead of returning a partial
 * archive that the UI could present as a successful backup.
 *
 * Names longer than the 100-byte ustar field use a pax `path` extended header;
 * the following header only carries a UTF-8-safe fallback name. Names that
 * cannot be represented safely (path too long, newline/NUL, backslash, or a
 * collision after Unicode/case folding) fail before any archive bytes are
 * produced.
 */

const TAR_BLOCK = 512;
const TAR_NAME_MAX = 100;
const TAR_MAX_OCTAL_SIZE = 0o77777777777;
const TAR_FILE_MODE = 0o644;
const TAR_DIR_MODE = 0o755;
const PAX_HEADER_NAME = '././@PaxHeader';
const MAX_LIST_PAGE_SIZE = 200;

const TEXT_ENCODER = new TextEncoder();

export type FolderArchiveErrorCode =
  | 'invalid-path'
  | 'empty'
  | 'limit'
  | 'incomplete-list'
  | 'invalid-entry'
  | 'name-collision'
  | 'name-unsupported'
  | 'size-mismatch'
  | 'download-failed';

/** Error that always means "no archive was published". `code` is stable for
 * tests and callers; `message` is suitable for a user-facing toast. */
export class FolderArchiveError extends Error {
  readonly code: FolderArchiveErrorCode;

  constructor(code: FolderArchiveErrorCode, message: string, options?: { cause?: unknown }) {
    super(message, options);
    this.name = 'FolderArchiveError';
    this.code = code;
  }
}

export type FolderArchiveLimits = {
  /** Maximum files plus directories in the archive. */
  maxEntries: number;
  /** Maximum sum of listed file sizes, before TAR headers/padding. */
  maxBytes: number;
  /** Maximum directory nesting below the selected folder. */
  maxDepth: number;
  /** Maximum UTF-8 bytes of one relative archive path. */
  maxPathBytes: number;
  /** Listing page size; the firmware clamps this to FILES_LIST_MAX_LIMIT. */
  pageSize: number;
};

export const DEFAULT_FOLDER_ARCHIVE_LIMITS: Readonly<FolderArchiveLimits> = Object.freeze({
  maxEntries: 10_000,
  maxBytes: 256 * 1024 * 1024,
  maxDepth: 64,
  maxPathBytes: 4096,
  pageSize: MAX_LIST_PAGE_SIZE,
});

/** Structural subset of the firmware `/api/files` listing contract. */
export type FolderArchiveListingEntry = {
  name: string;
  path: string;
  is_dir: boolean;
  size: number;
  accessible?: boolean;
  invalid_name?: boolean;
  encoding_lossy?: boolean;
  error?: string;
};

export type FolderArchiveListingPage = {
  path?: string;
  entries: FolderArchiveListingEntry[];
  offset?: number;
  limit?: number;
  total?: number;
  has_more?: boolean;
  invalid_count?: number;
  inaccessible_count?: number;
  problem?: {
    invalid_count?: number;
    inaccessible_count?: number;
    detail?: string;
  } | null;
};

export type FolderArchiveListOptions = {
  signal?: AbortSignal;
  offset?: number;
  limit?: number;
};

/** Injected transport, so the traversal/TAR rules can run in Node tests and
 * so `client.ts` can keep the HTTP details and path encoding in one place. */
export type FolderArchiveSource = {
  list: (path: string, options: FolderArchiveListOptions) => Promise<FolderArchiveListingPage>;
  fileUrl: (path: string) => string;
  /** Defaults to globalThis.fetch. */
  fetch?: typeof fetch;
};

type ArchiveEntry =
  | { kind: 'dir'; path: string; relativeName: string; size: 0 }
  | { kind: 'file'; path: string; relativeName: string; size: number };

type ReservedName = { name: string; path: string };

type CollectState = {
  entries: ArchiveEntry[];
  names: Map<string, ReservedName>;
  visitedDirectories: Set<string>;
  totalBytes: number;
};

function utf8Length(value: string): number {
  return TEXT_ENCODER.encode(value).length;
}

function truncateUtf8(value: string, maxBytes: number): string {
  let bytes = 0;
  let result = '';
  for (const character of value) {
    const characterBytes = TEXT_ENCODER.encode(character).length;
    if (bytes + characterBytes > maxBytes) break;
    result += character;
    bytes += characterBytes;
  }
  return result;
}

function isAbortError(error: unknown, signal?: AbortSignal): boolean {
  if (signal?.aborted) return true;
  return (
    typeof error === 'object' &&
    error !== null &&
    'name' in error &&
    (error as { name?: unknown }).name === 'AbortError'
  );
}

function describeError(error: unknown): string {
  return error instanceof Error && error.message ? error.message : String(error);
}

function resolveLimits(overrides: Partial<FolderArchiveLimits> = {}): FolderArchiveLimits {
  const limits: FolderArchiveLimits = {
    ...DEFAULT_FOLDER_ARCHIVE_LIMITS,
    ...overrides,
  };
  const keys: (keyof FolderArchiveLimits)[] = [
    'maxEntries',
    'maxBytes',
    'maxDepth',
    'maxPathBytes',
    'pageSize',
  ];
  for (const key of keys) {
    const value = limits[key];
    if (!Number.isSafeInteger(value) || value <= 0) {
      throw new FolderArchiveError('limit', `Invalid folder export limit: ${key}=${value}`);
    }
  }
  if (limits.pageSize > MAX_LIST_PAGE_SIZE) {
    throw new FolderArchiveError(
      'limit',
      `Invalid folder export limit: pageSize must not exceed ${MAX_LIST_PAGE_SIZE}`,
    );
  }
  return limits;
}

function assertBasePath(path: string): void {
  if (
    typeof path !== 'string' ||
    !path.startsWith('/') ||
    path.includes('\0') ||
    path.includes('\r') ||
    path.includes('\n')
  ) {
    throw new FolderArchiveError('invalid-path', `Invalid folder path: ${String(path)}`);
  }
}

/** Mirrors http_server_build_child_relative_path(), including its treatment of
 * a base path with a trailing slash. The returned path is only used as the
 * authoritative retrieval path; archive names are built from entry.name. */
function childListingPath(parentPath: string, childName: string): string {
  return parentPath === '/' ? `/${childName}` : `${parentPath}/${childName}`;
}

function validateListingName(name: string, path: string): void {
  if (typeof name !== 'string' || name.length === 0) {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${path} contains an entry with an empty name.`,
    );
  }
  if (
    name === '.' ||
    name === '..' ||
    name.includes('/') ||
    name.includes('\\') ||
    name.includes('\0') ||
    name.includes('\r') ||
    name.includes('\n')
  ) {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${path} contains an unsafe archive name ${JSON.stringify(name)}.`,
    );
  }
}

function validateListingEntry(entry: FolderArchiveListingEntry, parentPath: string): string {
  if (!entry || typeof entry !== 'object') {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${parentPath} returned a malformed entry.`,
    );
  }
  const name = entry.name;
  validateListingName(name, parentPath);
  if (
    entry.accessible === false ||
    entry.invalid_name === true ||
    entry.encoding_lossy === true ||
    (typeof entry.error === 'string' && entry.error.length > 0)
  ) {
    const reason = entry.error || (entry.encoding_lossy ? 'unrepresentable_name' : 'inaccessible');
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${childListingPath(parentPath, name)} is not exportable (${reason}).`,
    );
  }
  if (typeof entry.is_dir !== 'boolean') {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${parentPath}/${name} has no valid entry type.`,
    );
  }
  const expectedPath = childListingPath(parentPath, name);
  if (typeof entry.path !== 'string' || entry.path !== expectedPath) {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${parentPath}/${name} has an unexpected retrieval path.`,
    );
  }
  if (!entry.is_dir && (!Number.isSafeInteger(entry.size) || entry.size < 0)) {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${expectedPath} has an invalid size.`,
    );
  }
  return name;
}

function readProblemCount(value: unknown, label: string, path: string): number {
  if (value === undefined || value === null) return 0;
  if (typeof value !== 'number' || !Number.isSafeInteger(value) || value < 0) {
    throw new FolderArchiveError(
      'incomplete-list',
      `File list for ${path} reported an invalid ${label}.`,
    );
  }
  return value;
}

async function listDirectory(
  path: string,
  remainingEntries: number,
  source: FolderArchiveSource,
  signal: AbortSignal | undefined,
  limits: FolderArchiveLimits,
): Promise<FolderArchiveListingEntry[]> {
  const result: FolderArchiveListingEntry[] = [];
  let offset = 0;
  let expectedTotal: number | undefined;

  for (;;) {
    signal?.throwIfAborted();
    let page: FolderArchiveListingPage;
    try {
      page = await source.list(path, {
        signal,
        offset,
        limit: limits.pageSize,
      });
    } catch (error) {
      if (isAbortError(error, signal)) throw error;
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} failed at offset ${offset}: ${describeError(error)}`,
        { cause: error },
      );
    }
    if (!page || typeof page !== 'object' || !Array.isArray(page.entries)) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} returned no entry array at offset ${offset}.`,
      );
    }
    if (page.path !== undefined && page.path !== path) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} answered for ${String(page.path)} at offset ${offset}.`,
      );
    }

    const invalidCount = Math.max(
      readProblemCount(page.invalid_count, 'invalid_count', path),
      readProblemCount(page.problem?.invalid_count, 'problem.invalid_count', path),
    );
    const inaccessibleCount = Math.max(
      readProblemCount(page.inaccessible_count, 'inaccessible_count', path),
      readProblemCount(page.problem?.inaccessible_count, 'problem.inaccessible_count', path),
    );
    if (invalidCount > 0 || inaccessibleCount > 0) {
      throw new FolderArchiveError(
        'invalid-entry',
        `Folder export stopped: ${path} has ${invalidCount} invalid and ` +
          `${inaccessibleCount} inaccessible entries; the archive would be incomplete.`,
      );
    }

    const total = page.total;
    if (typeof total !== 'number' || !Number.isSafeInteger(total) || total < 0) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} did not report a valid total at offset ${offset}.`,
      );
    }
    if (expectedTotal === undefined) {
      expectedTotal = total;
    } else if (total !== expectedTotal) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} changed its total from ${expectedTotal} to ${total}.`,
      );
    }
    if (total > remainingEntries) {
      throw new FolderArchiveError(
        'limit',
        `Folder export stopped: ${path} needs ${total} entries but only ` +
          `${remainingEntries} remain below the ${limits.maxEntries}-entry limit.`,
      );
    }
    if (page.offset !== undefined && page.offset !== offset) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} returned offset ${String(page.offset)} instead of ${offset}.`,
      );
    }
    if (typeof page.has_more !== 'boolean') {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} did not report has_more at offset ${offset}.`,
      );
    }
    const pageEntries = page.entries;
    if (pageEntries.length > limits.pageSize) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} returned more entries than requested.`,
      );
    }
    const consumed = offset + pageEntries.length;
    if (consumed > total) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} returned entries past its total (${consumed} > ${total}).`,
      );
    }
    const expectedMore = consumed < total;
    if (page.has_more !== expectedMore) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} is inconsistent: has_more=${page.has_more}, ` +
          `consumed=${consumed}, total=${total}.`,
      );
    }
    if (expectedMore && pageEntries.length === 0) {
      throw new FolderArchiveError(
        'incomplete-list',
        `File list for ${path} stopped at ${offset} of ${total} entries.`,
      );
    }

    result.push(...pageEntries);
    offset = consumed;
    if (!expectedMore) break;
  }

  if (expectedTotal === undefined || offset !== expectedTotal) {
    throw new FolderArchiveError(
      'incomplete-list',
      `File list for ${path} did not prove completeness.`,
    );
  }
  return result;
}

function reserveArchiveName(state: CollectState, relativeName: string, path: string): void {
  // FAT extract targets are usually case-insensitive, and some hosts
  // normalize Unicode, so reject both exact and folded duplicates up front.
  const key = relativeName.normalize('NFC').toLowerCase();
  const previous = state.names.get(key);
  if (previous) {
    throw new FolderArchiveError(
      'name-collision',
      `Folder export stopped: ${JSON.stringify(previous.name)} (${previous.path}) and ` +
        `${JSON.stringify(relativeName)} (${path}) collide in the TAR.`,
    );
  }
  state.names.set(key, { name: relativeName, path });
}

function pushEntry(state: CollectState, entry: ArchiveEntry, limits: FolderArchiveLimits): void {
  if (state.entries.length >= limits.maxEntries) {
    throw new FolderArchiveError(
      'limit',
      `Folder export stopped at the ${limits.maxEntries}-entry safety limit ` +
        '(files and directories); the archive would be incomplete.',
    );
  }
  state.entries.push(entry);
}

async function collectDirectory(
  directoryPath: string,
  relativePrefix: string,
  depth: number,
  state: CollectState,
  source: FolderArchiveSource,
  signal: AbortSignal | undefined,
  limits: FolderArchiveLimits,
): Promise<void> {
  if (state.visitedDirectories.has(directoryPath)) {
    throw new FolderArchiveError(
      'invalid-entry',
      `Folder export stopped: ${directoryPath} was reached more than once.`,
    );
  }
  state.visitedDirectories.add(directoryPath);
  const remainingEntries = limits.maxEntries - state.entries.length;
  if (remainingEntries <= 0) {
    throw new FolderArchiveError(
      'limit',
      `Folder export stopped at the ${limits.maxEntries}-entry safety limit ` +
        '(files and directories); the archive would be incomplete.',
    );
  }

  const children = await listDirectory(directoryPath, remainingEntries, source, signal, limits);

  for (const child of children) {
    signal?.throwIfAborted();
    const name = validateListingEntry(child, directoryPath);
    const relativeName = relativePrefix ? `${relativePrefix}/${name}` : name;
    const isDirectory = child.is_dir;
    const archiveName = isDirectory ? `${relativeName}/` : relativeName;
    if (utf8Length(archiveName) > limits.maxPathBytes) {
      throw new FolderArchiveError(
        'name-unsupported',
        `Folder export stopped: ${child.path} exceeds the ` +
          `${limits.maxPathBytes}-byte archive path limit.`,
      );
    }
    reserveArchiveName(state, relativeName, child.path);

    if (isDirectory) {
      if (depth + 1 > limits.maxDepth) {
        throw new FolderArchiveError(
          'limit',
          `Folder export stopped: ${child.path} exceeds the ${limits.maxDepth}-level ` +
            'directory nesting safety limit.',
        );
      }
      pushEntry(state, { kind: 'dir', path: child.path, relativeName, size: 0 }, limits);
      await collectDirectory(child.path, relativeName, depth + 1, state, source, signal, limits);
      continue;
    }

    const size = child.size;
    if (size > limits.maxBytes - state.totalBytes) {
      throw new FolderArchiveError(
        'limit',
        `Folder export stopped: ${child.path} would push the archive above the ` +
          `${limits.maxBytes}-byte safety limit.`,
      );
    }
    pushEntry(state, { kind: 'file', path: child.path, relativeName, size }, limits);
    state.totalBytes += size;
  }
}

async function collectFolderEntries(
  basePath: string,
  source: FolderArchiveSource,
  options: { signal?: AbortSignal; limits?: Partial<FolderArchiveLimits> } = {},
): Promise<ArchiveEntry[]> {
  assertBasePath(basePath);
  const limits = resolveLimits(options.limits);
  const state: CollectState = {
    entries: [],
    names: new Map(),
    visitedDirectories: new Set(),
    totalBytes: 0,
  };
  await collectDirectory(basePath, '', 0, state, source, options.signal, limits);
  return state.entries;
}

function writeBytes(target: Uint8Array, offset: number, length: number, value: string): void {
  const bytes = TEXT_ENCODER.encode(value);
  if (bytes.length > length) {
    throw new FolderArchiveError(
      'name-unsupported',
      `Cannot write ${bytes.length} bytes into a ${length}-byte TAR field.`,
    );
  }
  target.set(bytes, offset);
}

function writeOctal(target: Uint8Array, offset: number, length: number, value: number): void {
  if (!Number.isSafeInteger(value) || value < 0) {
    throw new FolderArchiveError('name-unsupported', `Invalid TAR numeric field: ${value}`);
  }
  const digits = value.toString(8);
  if (digits.length > length - 1) {
    throw new FolderArchiveError(
      'name-unsupported',
      `TAR numeric field overflow: ${value} needs ${digits.length} octal digits.`,
    );
  }
  writeBytes(target, offset, length - 1, digits.padStart(length - 1, '0'));
  target[offset + length - 1] = 0;
}

function tarHeader(
  name: string,
  size: number,
  typeFlag: '0' | '5' | 'x',
  mode: number,
): Uint8Array<ArrayBuffer> {
  if (utf8Length(name) > TAR_NAME_MAX) {
    throw new FolderArchiveError(
      'name-unsupported',
      `TAR header name is longer than ${TAR_NAME_MAX} UTF-8 bytes.`,
    );
  }
  if (!Number.isSafeInteger(size) || size < 0 || size > TAR_MAX_OCTAL_SIZE) {
    throw new FolderArchiveError('name-unsupported', `Unsupported TAR entry size: ${size}`);
  }

  const header = new Uint8Array(TAR_BLOCK);
  writeBytes(header, 0, TAR_NAME_MAX, name);
  writeOctal(header, 100, 8, mode);
  writeOctal(header, 108, 8, 0);
  writeOctal(header, 116, 8, 0);
  writeOctal(header, 124, 12, size);
  writeOctal(header, 136, 12, 0);
  header[156] = typeFlag.charCodeAt(0);
  writeBytes(header, 257, 6, 'ustar\0');
  writeBytes(header, 263, 2, '00');
  writeBytes(header, 265, 32, 'root');
  writeBytes(header, 297, 32, 'root');
  writeOctal(header, 329, 8, 0);
  writeOctal(header, 337, 8, 0);

  // The checksum is computed with the checksum field filled with spaces.
  for (let i = 148; i < 156; i++) header[i] = 0x20;
  let checksum = 0;
  for (const byte of header) checksum += byte;
  writeOctal(header, 148, 7, checksum);
  header[155] = 0x20;
  return header;
}

/** Build one pax extended record (`<length> path=<value>\n`). The length
 * includes its own digits, the separating space and the trailing newline. */
function paxPathRecord(path: string): Uint8Array<ArrayBuffer> {
  const payload = TEXT_ENCODER.encode(`path=${path}\n`);
  let length = payload.length + 2;
  for (;;) {
    const prefix = TEXT_ENCODER.encode(`${length} `);
    const candidateLength = prefix.length + payload.length;
    if (candidateLength === length) {
      const record = new Uint8Array(length);
      record.set(prefix, 0);
      record.set(payload, prefix.length);
      return record;
    }
    length = candidateLength;
  }
}

function paddingLength(length: number): number {
  return (TAR_BLOCK - (length % TAR_BLOCK)) % TAR_BLOCK;
}

function appendPadding(parts: BlobPart[], length: number): void {
  const padding = paddingLength(length);
  if (padding > 0) parts.push(new Uint8Array(padding));
}

function tarEntryParts(entry: ArchiveEntry): Uint8Array<ArrayBuffer>[] {
  const isDirectory = entry.kind === 'dir';
  const archiveName = isDirectory ? `${entry.relativeName}/` : entry.relativeName;
  const size = isDirectory ? 0 : entry.size;
  const typeFlag = isDirectory ? '5' : '0';
  const mode = isDirectory ? TAR_DIR_MODE : TAR_FILE_MODE;

  if (utf8Length(archiveName) <= TAR_NAME_MAX) {
    return [tarHeader(archiveName, size, typeFlag, mode)];
  }

  const pax = paxPathRecord(archiveName);
  const parts: Uint8Array<ArrayBuffer>[] = [
    tarHeader(PAX_HEADER_NAME, pax.length, 'x', TAR_FILE_MODE),
    pax,
  ];
  appendPadding(parts, pax.length);
  // Readers that understand pax replace this UTF-8-safe fallback with the full
  // `path` value above; no two entries rely on the fallback itself. Keep the
  // trailing slash for directory headers even when the fallback is truncated.
  const fallback = truncateUtf8(archiveName, isDirectory ? TAR_NAME_MAX - 1 : TAR_NAME_MAX);
  parts.push(tarHeader(isDirectory ? `${fallback}/` : fallback, size, typeFlag, mode));
  return parts;
}

async function downloadListedFile(
  entry: Extract<ArchiveEntry, { kind: 'file' }>,
  source: FolderArchiveSource,
  fetchImpl: typeof fetch,
  signal: AbortSignal | undefined,
): Promise<Uint8Array<ArrayBuffer>> {
  signal?.throwIfAborted();
  let response: Response;
  try {
    response = await fetchImpl(source.fileUrl(entry.path), { cache: 'no-store', signal });
  } catch (error) {
    if (isAbortError(error, signal)) throw error;
    throw new FolderArchiveError(
      'download-failed',
      `Failed to download ${entry.path}: ${describeError(error)}`,
      { cause: error },
    );
  }
  if (!response.ok) {
    throw new FolderArchiveError(
      'download-failed',
      `Failed to download ${entry.path}: HTTP ${response.status}`,
    );
  }

  const declaredLength = response.headers.get('content-length');
  if (declaredLength !== null && declaredLength.trim() !== '') {
    const declared = Number(declaredLength);
    if (!Number.isSafeInteger(declared) || declared < 0 || declared !== entry.size) {
      throw new FolderArchiveError(
        'size-mismatch',
        `${entry.path}: server declared ${declaredLength} bytes but the listing ` +
          `reported ${entry.size}; the archive was not created.`,
      );
    }
  }

  let buffer: ArrayBuffer;
  try {
    buffer = await response.arrayBuffer();
  } catch (error) {
    if (isAbortError(error, signal)) throw error;
    throw new FolderArchiveError(
      'download-failed',
      `Failed to download ${entry.path}: ${describeError(error)}`,
      { cause: error },
    );
  }
  const bytes = new Uint8Array(buffer);
  if (bytes.length !== entry.size) {
    throw new FolderArchiveError(
      'size-mismatch',
      `${entry.path}: downloaded ${bytes.length} bytes but the listing reported ` +
        `${entry.size}; the archive was not created.`,
    );
  }
  return bytes;
}

/**
 * Build a TAR for `basePath` and return it only if the complete tree was
 * listed and every file matched its listed size. The selected folder itself is
 * not added as a member; its children (including empty directories) are.
 *
 * @throws FolderArchiveError for every incomplete/invalid export condition, or
 *         the original AbortError when `signal` is aborted.
 */
export async function downloadFolderArchive(
  basePath: string,
  source: FolderArchiveSource,
  options: {
    signal?: AbortSignal;
    onProgress?: (done: number, total: number) => void;
    limits?: Partial<FolderArchiveLimits>;
  } = {},
): Promise<Blob> {
  const entries = await collectFolderEntries(basePath, source, {
    signal: options.signal,
    limits: options.limits,
  });
  if (entries.length === 0) {
    throw new FolderArchiveError('empty', 'No files or folders found in directory');
  }

  const fileCount = entries.reduce((count, entry) => count + (entry.kind === 'file' ? 1 : 0), 0);
  const fetchImpl: typeof fetch = source.fetch ?? globalThis.fetch.bind(globalThis);
  const parts: BlobPart[] = [];
  let completed = 0;

  for (const entry of entries) {
    options.signal?.throwIfAborted();
    const headerParts = tarEntryParts(entry);
    parts.push(...headerParts);
    if (entry.kind === 'dir') continue;

    const content = await downloadListedFile(entry, source, fetchImpl, options.signal);
    parts.push(content);
    appendPadding(parts, content.length);
    completed += 1;
    options.onProgress?.(completed, fileCount);
  }

  options.signal?.throwIfAborted();
  parts.push(new Uint8Array(TAR_BLOCK * 2));
  return new Blob(parts, { type: 'application/x-tar' });
}
