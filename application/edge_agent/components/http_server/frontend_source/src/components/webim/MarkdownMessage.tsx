import { Show, type Component } from 'solid-js';
import DOMPurify from 'dompurify';
import { marked } from 'marked';

const MARKDOWN_SANITIZE_CONFIG = {
  ALLOWED_TAGS: [
    'a',
    'blockquote',
    'br',
    'code',
    'em',
    'h1',
    'h2',
    'h3',
    'h4',
    'h5',
    'h6',
    'hr',
    'li',
    'ol',
    'p',
    'pre',
    's',
    'strong',
    'table',
    'tbody',
    'td',
    'th',
    'thead',
    'tr',
    'ul',
  ],
  ALLOWED_ATTR: ['href', 'title'],
  ALLOWED_URI_REGEXP: /^(?:(?:(?:https?|mailto|tel):|[#/]))/i,
};

function escapeMarkdownHtml(text: string): string {
  return text.replace(/</g, '&lt;').replace(/>/g, '&gt;');
}

export async function loadMarkdownRuntime(): Promise<void> {
  // Markdown libraries are bundled with the firmware UI; no external request is needed.
}

function renderMarkdown(text: string): string {
  const html = marked.parse(escapeMarkdownHtml(text), { async: false });
  if (typeof html !== 'string') {
    return '';
  }
  return DOMPurify.sanitize(html, MARKDOWN_SANITIZE_CONFIG);
}

export const MarkdownMessage: Component<{
  preview: boolean;
  text: string;
  onCopyCode?: (code: string) => void;
}> = (props) => (
  <Show
    when={props.preview}
    fallback={<p class="m-0 whitespace-pre-wrap break-words">{props.text}</p>}
  >
    <div
      class="webim-markdown break-words"
      innerHTML={renderMarkdown(props.text)}
      onClick={(event) => {
        const target = event.target as HTMLElement | null;
        const pre = target?.closest('pre');
        if (!pre || !props.onCopyCode) return;
        props.onCopyCode(pre.innerText);
      }}
    />
  </Show>
);
