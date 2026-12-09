/** Attachment references in persisted Web Chat user messages. Never parse
 * arbitrary URLs or paths outside the Web Chat upload directory. */
export function splitWebimAttachments(text: string): { text: string; files: string[] } {
  const files: string[] = [];
  const lines = text.split('\n');
  while (lines.length && files.length < 4) {
    const line = lines[lines.length - 1]!;
    if (!/^\/files\/inbox\/webim\/[A-Za-z0-9_-][A-Za-z0-9._-]{0,179}$/.test(line) ||
        line.includes('..')) break;
    files.unshift(line.slice('/files'.length));
    lines.pop();
  }
  return { text: lines.join('\n'), files };
}

export function webimAttachmentUrl(path: string): string {
  return '/files' + path.split('/').map(encodeURIComponent).join('/');
}
