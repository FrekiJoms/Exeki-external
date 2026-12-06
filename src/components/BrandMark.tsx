type BrandMarkProps = {
  size?: number;
  className?: string;
};

/**
 * The Exeki bracket-and-dot mark from src-tauri/icons/exeki.svg, rendered
 * inline so the titlebar, empty states, About dialog, and favicon share one mark.
 */
export function BrandMark({ size = 20, className }: BrandMarkProps) {
  return (
    <svg
      className={className}
      width={size}
      height={size}
      viewBox="0 0 1024 1024"
      aria-hidden="true"
      focusable="false"
    >
      <rect x="40" y="40" width="944" height="944" rx="210" fill="#111720" />
      <path
        d="M456 270h-44c-69 0-92 42-92 112v70c0 35-22 58-69 70 47 12 69 35 69 70v70c0 70 23 112 92 112h44"
        fill="none"
        stroke="#8bd3d2"
        strokeWidth="56"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <path
        d="M568 270h44c69 0 92 42 92 112v70c0 35 22 58 69 70-47 12-69 35-69 70v70c0 70-23 112-92 112h-44"
        fill="none"
        stroke="#8bd3d2"
        strokeWidth="56"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
      <circle cx="512" cy="512" r="23" fill="#d8b77c" />
    </svg>
  );
}
