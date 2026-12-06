import { memo, useState, type KeyboardEvent as ReactKeyboardEvent } from "react";
import {
  ChevronDown,
  ChevronRight,
  FileCode2,
  Folder,
  FolderOpen,
  PanelLeftClose,
  RefreshCw,
  RotateCcw,
} from "lucide-react";
import { baseName, prettyPath } from "../lib/format";
import type { RuntimeMode } from "../lib/runtimeCopy";
import { runtimeCopy } from "../lib/runtimeCopy";
import type { TreeEntry } from "../types";
import { BrandMark } from "./BrandMark";

type TreeNode = {
  entry: TreeEntry;
  children: TreeNode[];
};

type FlatRow = {
  node: TreeNode;
  level: number;
  expanded: boolean;
};

type ExplorerProps = {
  workspace: string;
  files: TreeEntry[];
  loading: boolean;
  error: string;
  activePath: string | null;
  recentWorkspaces: string[];
  mode: RuntimeMode;
  onOpenWorkspace: () => void;
  onOpenRecentWorkspace: (path: string) => void;
  onOpenFile: (path: string) => void;
  onRefresh: () => void;
  onCollapse: () => void;
};

export const Explorer = memo(function Explorer({
  workspace,
  files,
  loading,
  error,
  activePath,
  recentWorkspaces,
  mode,
  onOpenWorkspace,
  onOpenRecentWorkspace,
  onOpenFile,
  onRefresh,
  onCollapse,
}: ExplorerProps) {
  const [collapsed, setCollapsed] = useState<Set<string>>(() => new Set());
  const [rootOpen, setRootOpen] = useState(true);
  const [focusedIndex, setFocusedIndex] = useState(0);

  const roots = buildTree(rootOpen ? files : []);
  const rows = flattenTree(roots, collapsed);
  const copy = runtimeCopy[mode];

  const toggleFolder = (path: string) => {
    setCollapsed((current) => {
      const next = new Set(current);
      if (next.has(path)) next.delete(path);
      else next.add(path);
      return next;
    });
  };

  const focusRow = (container: HTMLElement, index: number) => {
    const clamped = Math.max(0, Math.min(index, rows.length - 1));
    const target = container.querySelector<HTMLButtonElement>(`[data-tree-row="${clamped}"]`);
    target?.focus();
    if (target) setFocusedIndex(clamped);
  };

  const onTreeKeyDown = (event: ReactKeyboardEvent<HTMLDivElement>) => {
    const container = event.currentTarget;
    const active = document.activeElement as HTMLElement | null;
    const activeRow = active?.closest<HTMLButtonElement>("[data-tree-row]");
    const index = activeRow ? Number(activeRow.dataset.treeRow) : -1;
    if (index < 0) return;
    const row = rows[index];
    if (!row) return;

    switch (event.key) {
      case "ArrowDown":
        event.preventDefault();
        focusRow(container, index + 1);
        break;
      case "ArrowUp":
        event.preventDefault();
        focusRow(container, index - 1);
        break;
      case "Home":
        event.preventDefault();
        focusRow(container, 0);
        break;
      case "End":
        event.preventDefault();
        focusRow(container, rows.length - 1);
        break;
      case "ArrowRight":
        if (row.node.entry.is_dir) {
          event.preventDefault();
          if (row.expanded) focusRow(container, index + 1);
          else toggleFolder(row.node.entry.path);
        }
        break;
      case "ArrowLeft": {
        if (row.node.entry.is_dir && row.expanded) {
          event.preventDefault();
          toggleFolder(row.node.entry.path);
          break;
        }
        event.preventDefault();
        for (let parent = index - 1; parent >= 0; parent -= 1) {
          if (rows[parent].level < row.level) {
            focusRow(container, parent);
            break;
          }
        }
        break;
      }
      default:
        break;
    }
  };

  const hasFiles = files.some((entry) => !entry.is_dir);

  return (
    <div className="explorer-shell">
      <div className="pane-heading">
        <span>Explorer</span>
        <div className="pane-actions">
          <button
            type="button"
            className="icon-btn"
            aria-label="Refresh workspace"
            title="Refresh workspace"
            onClick={onRefresh}
            disabled={!workspace}
          >
            <RefreshCw size={14} />
          </button>
          <button
            type="button"
            className="icon-btn"
            aria-label="Collapse explorer"
            title="Collapse explorer (Ctrl+B)"
            onClick={onCollapse}
          >
            <PanelLeftClose size={15} />
          </button>
        </div>
      </div>

      <div className="tree-root-row">
        <button
          type="button"
          className="tree-root-toggle"
          aria-expanded={rootOpen}
          title={workspace || "Open a workspace"}
          onClick={() => setRootOpen((value) => !value)}
        >
          {rootOpen ? <ChevronDown size={14} /> : <ChevronRight size={14} />}
          <Folder size={14} />
          <span>{workspace ? baseName(workspace) : "No workspace"}</span>
        </button>
        <button
          type="button"
          className="icon-btn icon-btn-xs"
          aria-label="Open workspace"
          title="Open workspace"
          onClick={onOpenWorkspace}
        >
          <FolderOpen size={14} />
        </button>
      </div>

      <div className="explorer-scroll">
        {loading ? (
          <div className="tree-skeleton" aria-label="Loading workspace">
            {Array.from({ length: 6 }).map((_, index) => (
              <span key={index} style={{ width: `${52 + ((index * 13) % 34)}%` }} />
            ))}
          </div>
        ) : !workspace ? (
          <div className="explorer-welcome">
            <BrandMark size={38} className="explorer-mark" />
            <strong>Open a Luau workspace</strong>
            <span>Choose a folder to browse `.luau` files, or start with the open editor tab.</span>
            <button type="button" className="btn btn-primary btn-sm" onClick={onOpenWorkspace}>
              <FolderOpen size={14} />
              Open workspace
            </button>
            {recentWorkspaces.length ? (
              <div className="recent-list">
                <span className="menu-label">Recent workspaces</span>
                {recentWorkspaces.slice(0, 4).map((path) => (
                  <button
                    key={path}
                    type="button"
                    className="recent-row"
                    title={path}
                    onClick={() => onOpenRecentWorkspace(path)}
                  >
                    <RotateCcw size={12} />
                    <span>{prettyPath(path)}</span>
                  </button>
                ))}
              </div>
            ) : null}
          </div>
        ) : error ? (
          <div className="explorer-error" role="alert">
            <strong>Could not load this workspace</strong>
            <span>{error}</span>
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={13} />
              Retry
            </button>
          </div>
        ) : !hasFiles ? (
          <div className="explorer-welcome">
            <span className="tree-empty-mark">
              <FileCode2 size={18} />
            </span>
            <strong>No Luau files yet</strong>
            <span>Save a `.luau` file into this folder to see it here.</span>
            <button type="button" className="btn btn-secondary btn-sm" onClick={onRefresh}>
              <RefreshCw size={13} />
              Refresh
            </button>
          </div>
        ) : (
          <div
            className="tree"
            role="tree"
            aria-label="Workspace files"
            onKeyDown={onTreeKeyDown}
          >
            {rows.map((row, index) => {
              const folder = row.node.entry.is_dir;
              const name = baseName(row.node.entry.path);
              const expanded = row.expanded;
              return (
                <button
                  key={row.node.entry.path}
                  type="button"
                  role="treeitem"
                  aria-level={row.level + 1}
                  aria-expanded={folder ? expanded : undefined}
                  aria-selected={!folder ? row.node.entry.path === activePath : undefined}
                  data-tree-row={index}
                  tabIndex={index === focusedIndex ? 0 : -1}
                  className={`tree-row ${folder ? "tree-folder" : "tree-file"} ${!folder && row.node.entry.path === activePath ? "selected" : ""}`}
                  style={{ paddingLeft: `${10 + row.level * 14}px` }}
                  title={row.node.entry.path}
                  onFocus={() => setFocusedIndex(index)}
                  onClick={() => {
                    if (folder) toggleFolder(row.node.entry.path);
                    else onOpenFile(row.node.entry.path);
                  }}
                >
                  <span className="tree-chevron" aria-hidden="true">
                    {folder ? (expanded ? <ChevronDown size={13} /> : <ChevronRight size={13} />) : null}
                  </span>
                  {folder ? (
                    expanded ? <FolderOpen size={14} /> : <Folder size={14} />
                  ) : (
                    <FileCode2 size={14} />
                  )}
                  <span className="tree-name">{name}</span>
                </button>
              );
            })}
          </div>
        )}
      </div>

      <div className="explorer-footer">
        <span className="footer-label">Runtime APIs</span>
        <div className="api-chips">
          {copy.apis.map((api) => (
            <span key={api} className="api-chip">{api}</span>
          ))}
        </div>
        <span className="api-note" title={copy.description}>{copy.limits}</span>
      </div>
    </div>
  );
});

function buildTree(entries: TreeEntry[]): TreeNode[] {
  const roots: TreeNode[] = [];
  const stack: { depth: number; node: TreeNode }[] = [];
  for (const entry of entries) {
    const node: TreeNode = { entry, children: [] };
    while (stack.length && stack[stack.length - 1].depth >= entry.depth) stack.pop();
    if (stack.length) stack[stack.length - 1].node.children.push(node);
    else roots.push(node);
    stack.push({ depth: entry.depth, node });
  }
  return roots;
}

function flattenTree(nodes: TreeNode[], collapsed: Set<string>, level = 0): FlatRow[] {
  const rows: FlatRow[] = [];
  for (const node of nodes) {
    const expanded = !collapsed.has(node.entry.path);
    rows.push({ node, level, expanded });
    if (node.children.length && expanded) {
      rows.push(...flattenTree(node.children, collapsed, level + 1));
    }
  }
  return rows;
}
