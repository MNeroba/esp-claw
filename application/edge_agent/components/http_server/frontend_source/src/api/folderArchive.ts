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
 *
 * Snapshot policy: the browser never receives a server-side snapshot. Instead
 * it captures the complete listing before downloading, re-lists the same tree
 * after all bodies are assembled, and aborts with a `changed` error if a path
 * was removed or added, or if an entry's type, size, ETag, modification time or
 * SHA-256 identity changed. Any optional identity exposed by the server is
 * compared as well: a listing ETag against the download response ETag and a
 * listing modification time against `Last-Modified`, then both against the
 * final listing. Downloaded bytes are hashed in memory (SHA-256) up to a
 * bounded total so a server-provided content hash can be verified without a
 * second download or a server snapshot.
 *
 * This is change detection, not an atomic snapshot. The server listing has no
 * version identity today, so a same-size, same-path content replacement that
 * keeps the reported size is only detected when the server (or a future
 * manifest) exposes ETag, mtime or SHA-256 identity. A mutation that happens
 * after a directory's final page has been re-listed is outside the guarantee.
 */

import { sha256 } from '@noble/hashes/sha2.js';
import { bytesToHex } from '@noble/hashes/utils.js';

const TAR_BLOCK = 512;
const TAR_NAME_MAX = 100;
const TAR_MAX_OCTAL_SIZE = 0o77777777777;
const TAR_FILE_MODE = 0o644;
const TAR_DIR_MODE = 0o755;
const PAX_HEADER_NAME = '././@PaxHeader';
const MAX_LIST_PAGE_SIZE = 200;
const DEFAULT_MAX_HASH_BYTES = 32 * 1024 * 1024;
const SHA256_HEX = /^[0-9a-f]{64}$/i;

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
  | 'download-failed'
  | 'changed';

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
  /** Maximum sum of downloaded bytes hashed for change detection. Files above
   * the remaining budget are not hashed; an expected hash for such a file
   * fails the export explicitly instead of being skipped silently. */
  maxHashBytes: number;
};

export const DEFAULT_FOLDER_ARCHIVE_LIMITS: Readonly<FolderArchiveLimits> = Object.freeze({
  maxEntries: 10_000,
  maxBytes: 256 * 1024 * 1024,
  maxDepth: 64,
  maxPathBytes: 4096,
  pageSize: MAX_LIST_PAGE_SIZE,
  maxHashBytes: DEFAULT_MAX_HASH_BYTES,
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
  /** Optional server version token. Compared with the download response ETag
   * and the final listing when both sides expose it. */
  etag?: string;
  /** Optional POSIX modification time in seconds. Compared with the download
   * response `Last-Modified` and the final listing when both sides expose it. */
  mtime?: number;
  /** Optional lowercase SHA-256 hex digest of the file content. A bounded
   * amount of downloaded bytes is hashed and compared against it. */
  sha256?: string;
};

export type FolderArchiveListingPage = {
  path?: string;
  entries: FolderArchiveListingEntry[];
  offset?: number;
  limit?: number;
  total?: number;
  has_more?: boolean;
  /** False when the server could not hash every file in this page. */
  hash_complete?: boolean;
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

type EntryIdentity = {
  etag?: string;
  mtime?: number;
  sha256?: string;
};

type ArchiveEntry = (
  | { kind: 'dir'; path: string; relativeName: string; size: 0 }
  | { kind: 'file'; path: string; relativeName: string; size: number }
) & { identity: EntryIdentity };

/** Version information observed while downloading one file. `contentSha256` is
 * present only when the file's bytes fit inside the hash budget. */
type DownloadRecord = {
  etag?: string;
  lastModified?: string;
  contentSha256?: string;
};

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
    'maxHashBytes',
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

function readListingIdentity(
  entry: FolderArchiveListingEntry,
  path: string,
  isDirectory: boolean,
): EntryIdentity {
  const identity: EntryIdentity = {};
  if (entry.etag !== undefined) {
    if (typeof entry.etag !== 'string' || entry.etag.trim().length === 0) {
      throw new FolderArchiveError(
        'invalid-entry',
        `Folder export stopped: ${path} has an invalid version token.`,
      );
    }
    identity.etag = entry.etag.trim();
  }
  if (entry.mtime !== undefined) {
    if (!Number.isSafeInteger(entry.mtime) || entry.mtime < 0) {
      throw new FolderArchiveError(
        'invalid-entry',
        `Folder export stopped: ${path} has an invalid modification time.`,
      );
    }
    identity.mtime = entry.mtime;
  }
  if (!isDirectory && entry.sha256 !== undefined) {
    if (typeof entry.sha256 !== 'string' || !SHA256_HEX.test(entry.sha256)) {
      throw new FolderArchiveError(
        'invalid-entry',
        `Folder export stopped: ${path} has an invalid content hash.`,
      );
    }
    identity.sha256 = entry.sha256.toLowerCase();
  }
  return identity;
}

function validateListingEntry(
  entry: FolderArchiveListingEntry,
  parentPath: string,
): { name: string; identity: EntryIdentity } {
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
  return {
    name,
    identity: readListingIdentity(entry, expectedPath, entry.is_dir),
  };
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

    if (page.hash_complete === false) {
      throw new FolderArchiveError(
        'limit',
        `Folder export stopped: ${path} contains files outside the bounded ` +
          `content-hash budget; the archive cannot be proven unchanged.`,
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
    const { name, identity } = validateListingEntry(child, directoryPath);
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
      pushEntry(state, { kind: 'dir', path: child.path, relativeName, size: 0, identity }, limits);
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
    pushEntry(state, { kind: 'file', path: child.path, relativeName, size, identity }, limits);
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

type DownloadedFile = {
  bytes: Uint8Array<ArrayBuffer>;
  etag?: string;
  lastModified?: string;
};

async function downloadListedFile(
  entry: Extract<ArchiveEntry, { kind: 'file' }>,
  source: FolderArchiveSource,
  fetchImpl: typeof fetch,
  signal: AbortSignal | undefined,
): Promise<DownloadedFile> {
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
  const etag = response.headers.get('etag')?.trim() || undefined;
  const lastModified = response.headers.get('last-modified')?.trim() || undefined;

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
  return { bytes, etag, lastModified };
}

function normalizeEtag(value: string): string {
  let token = value.trim();
  if (token.startsWith('W/')) token = token.slice(2).trim();
  if (token.length >= 2 && token.startsWith('"') && token.endsWith('"')) {
    token = token.slice(1, -1);
  }
  return token;
}

function lastModifiedSeconds(value: string | undefined): number | undefined {
  if (!value) return undefined;
  const parsed = Date.parse(value);
  return Number.isFinite(parsed) ? Math.floor(parsed / 1000) : undefined;
}

function contentSha256Hex(bytes: Uint8Array): string {
  return bytesToHex(sha256(bytes));
}

function changedError(path: string, detail: string): FolderArchiveError {
  return new FolderArchiveError(
    'changed',
    `Folder export stopped: the folder changed during export: ${path} ${detail}. ` +
      'The archive was not created.',
  );
}

/** Compare the optional identities that both passes expose. Missing identity on
 * either side is not a change; it simply lowers the guarantee for that field. */
function assertIdentityUnchanged(before: ArchiveEntry, after: ArchiveEntry): void {
  const previous = before.identity;
  const current = after.identity;
  if (
    previous.etag !== undefined &&
    current.etag !== undefined &&
    normalizeEtag(previous.etag) !== normalizeEtag(current.etag)
  ) {
    throw changedError(before.path, 'changed its version token');
  }
  if (
    previous.mtime !== undefined &&
    current.mtime !== undefined &&
    previous.mtime !== current.mtime
  ) {
    throw changedError(before.path, 'changed its modification time');
  }
  if (
    previous.sha256 !== undefined &&
    current.sha256 !== undefined &&
    previous.sha256 !== current.sha256
  ) {
    throw changedError(before.path, 'changed its content hash');
  }
}

/** Catch a replacement that happened between the initial listing and the
 * download response without reading the body twice. */
function assertDownloadMetadata(
  entry: Extract<ArchiveEntry, { kind: 'file' }>,
  download: DownloadedFile,
): void {
  if (
    entry.identity.etag !== undefined &&
    download.etag !== undefined &&
    normalizeEtag(entry.identity.etag) !== normalizeEtag(download.etag)
  ) {
    throw changedError(entry.path, 'was replaced before or during its download');
  }
  if (entry.identity.mtime !== undefined) {
    const observed = lastModifiedSeconds(download.lastModified);
    if (observed !== undefined && observed !== entry.identity.mtime) {
      throw changedError(entry.path, 'was modified before or during its download');
    }
  }
}

/** Compare what the download observed with the final listing. This is the only
 * check that can see a same-size replacement that happened after the bytes were
 * read, and only when the server repeats its identity in the final listing. */
function assertDownloadStillCurrent(
  before: ArchiveEntry,
  after: ArchiveEntry,
  download: DownloadRecord,
): void {
  if (
    download.etag !== undefined &&
    after.identity.etag !== undefined &&
    normalizeEtag(download.etag) !== normalizeEtag(after.identity.etag)
  ) {
    throw changedError(before.path, 'changed after it was downloaded');
  }
  if (download.lastModified !== undefined && after.identity.mtime !== undefined) {
    const observed = lastModifiedSeconds(download.lastModified);
    if (observed !== undefined && observed !== after.identity.mtime) {
      throw changedError(before.path, 'changed after it was downloaded');
    }
  }
  if (
    download.contentSha256 !== undefined &&
    after.identity.sha256 !== undefined &&
    download.contentSha256 !== after.identity.sha256
  ) {
    throw changedError(before.path, 'changed after it was downloaded');
  }
}

/** Fail before the Blob when the re-listed inventory differs from the initial
 * one in any identity the client can observe. */
function assertInventoryUnchanged(
  initialEntries: ArchiveEntry[],
  finalEntries: ArchiveEntry[],
  downloads: Map<string, DownloadRecord>,
): void {
  const remaining = new Map(finalEntries.map((entry) => [entry.path, entry]));
  for (const before of initialEntries) {
    const after = remaining.get(before.path);
    if (!after) throw changedError(before.path, 'was removed');
    remaining.delete(before.path);
    if (before.kind !== after.kind) {
      throw changedError(before.path, 'was replaced by a different entry type');
    }
    if (before.kind === 'file' && after.kind === 'file' && before.size !== after.size) {
      throw changedError(before.path, `changed size from ${before.size} to ${after.size} bytes`);
    }
    assertIdentityUnchanged(before, after);
    const download = downloads.get(before.path);
    if (download) assertDownloadStillCurrent(before, after, download);
  }
  if (remaining.size > 0) {
    const added = remaining.values().next().value;
    if (added) throw changedError(added.path, 'was added');
  }
}

/**
 * Build a TAR for `basePath` and return it only if the complete tree was
 * listed, every file matched its listed size, and a bounded re-listing after
 * the downloads still describes exactly the same inventory. The selected folder
 * itself is not added as a member; its children (including empty directories)
 * are.
 *
 * A changed path, type, size, ETag, modification time or content hash aborts
 * with code `changed` before any Blob is published. Without server identity,
 * the policy cannot see a same-size, same-path content replacement; see the
 * module comment for the guarantee boundary.
 *
 * @throws FolderArchiveError for every incomplete/invalid/changed export
 *         condition, or the original AbortError when `signal` is aborted.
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
  const limits = resolveLimits(options.limits);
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
  const downloads = new Map<string, DownloadRecord>();
  let completed = 0;
  let hashedBytes = 0;

  for (const entry of entries) {
    options.signal?.throwIfAborted();
    const headerParts = tarEntryParts(entry);
    parts.push(...headerParts);
    if (entry.kind === 'dir') continue;

    const download = await downloadListedFile(entry, source, fetchImpl, options.signal);
    assertDownloadMetadata(entry, download);

    const expectedHash = entry.identity.sha256;
    let contentSha256: string | undefined;
    if (expectedHash !== undefined || hashedBytes + download.bytes.length <= limits.maxHashBytes) {
      if (hashedBytes + download.bytes.length > limits.maxHashBytes) {
        throw new FolderArchiveError(
          'limit',
          `Folder export stopped: ${entry.path} requires content hash verification but the ` +
            `${limits.maxHashBytes}-byte hash budget is exhausted; the archive was not created.`,
        );
      }
      contentSha256 = contentSha256Hex(download.bytes);
      hashedBytes += download.bytes.length;
      if (expectedHash !== undefined && contentSha256 !== expectedHash) {
        throw changedError(entry.path, 'changed content before or during its download');
      }
    }
    downloads.set(entry.path, {
      etag: download.etag,
      lastModified: download.lastModified,
      contentSha256,
    });

    parts.push(download.bytes);
    appendPadding(parts, download.bytes.length);
    completed += 1;
    options.onProgress?.(completed, fileCount);
  }

  options.signal?.throwIfAborted();
  let finalEntries: ArchiveEntry[];
  try {
    finalEntries = await collectFolderEntries(basePath, source, {
      signal: options.signal,
      limits: options.limits,
    });
  } catch (error) {
    if (error instanceof FolderArchiveError && error.code === 'incomplete-list') {
      throw new FolderArchiveError(
        'incomplete-list',
        `Folder export stopped: could not re-list ${basePath} after downloading, so the ` +
          `archive cannot be confirmed unchanged: ${error.message}`,
        { cause: error },
      );
    }
    throw error;
  }
  assertInventoryUnchanged(entries, finalEntries, downloads);

  options.signal?.throwIfAborted();
  parts.push(new Uint8Array(TAR_BLOCK * 2));
  return new Blob(parts, { type: 'application/x-tar' });
}
