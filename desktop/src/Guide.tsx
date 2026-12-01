import { useEffect, type ReactNode } from 'react';
// The user guide is built into the app, so it opens offline in the installed app.
import guide from '../../docs/DESKTOP.md?raw';

// Bold and code spans of the guide's Markdown.
function inline(text: string): ReactNode[] {
  return text.split(/(\*\*[^*]+\*\*|`[^`]+`)/).filter(Boolean).map((part, i) =>
    part.startsWith('**') ? <strong key={i}>{part.slice(2, -2)}</strong> : part.startsWith('`') ? <code key={i}>{part.slice(1, -1)}</code> : part);
}

// The guide uses headings, paragraphs and bullet lists only.
function blocks(markdown: string): ReactNode[] {
  return markdown.replace(/\r/g, '').trim().split(/\n\s*\n/).map((block, i) => {
    if (block.startsWith('# ')) return <h1 key={i}>{inline(block.slice(2))}</h1>;
    if (block.startsWith('## ')) return <h2 key={i}>{inline(block.slice(3))}</h2>;
    if (block.startsWith('- ')) return <ul key={i}>{block.split(/\n- /).map((item, j) => <li key={j}>{inline(item.replace(/^- /, '').replace(/\n\s+/g, ' '))}</li>)}</ul>;
    return <p key={i}>{inline(block.replace(/\n/g, ' '))}</p>;
  });
}

export function Guide({ onClose }: { onClose: () => void }) {
  useEffect(() => {
    const close = (e: KeyboardEvent) => { if (e.key === 'Escape') onClose(); };
    window.addEventListener('keydown', close);
    return () => window.removeEventListener('keydown', close);
  }, [onClose]);
  return <div className="guide-backdrop" onClick={onClose}>
    <div className="guide" role="dialog" aria-modal="true" aria-label="SpectraPack guide" onClick={e => e.stopPropagation()}>
      <button className="guide-close" aria-label="Close guide" onClick={onClose} autoFocus>×</button>
      <article>{blocks(guide)}</article>
    </div>
  </div>;
}
