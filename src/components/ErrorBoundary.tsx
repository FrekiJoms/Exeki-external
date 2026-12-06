import { Component, type ErrorInfo, type ReactNode } from "react";
import { AlertTriangle, RotateCcw } from "lucide-react";
import { BrandMark } from "./BrandMark";

type ErrorBoundaryProps = {
  children: ReactNode;
};

type ErrorBoundaryState = {
  error: Error | null;
};

export class ErrorBoundary extends Component<ErrorBoundaryProps, ErrorBoundaryState> {
  state: ErrorBoundaryState = { error: null };

  static getDerivedStateFromError(error: Error): ErrorBoundaryState {
    return { error };
  }

  componentDidCatch(error: Error, info: ErrorInfo) {
    console.error("Exeki UI error:", error, info.componentStack);
  }

  render() {
    if (this.state.error) {
      return (
        <main className="crash-screen">
          <div className="crash-card">
            <BrandMark size={42} />
            <span className="crash-kicker">Interface recovered</span>
            <h1>Something in the editor shell failed.</h1>
            <p>
              Your workspace files were not modified. Reload the window to rebuild the interface; any
              unsaved editor buffers may be lost.
            </p>
            <pre>{this.state.error.message}</pre>
            <div className="crash-actions">
              <button
                type="button"
                className="btn btn-primary"
                onClick={() => {
                  this.setState({ error: null });
                  window.location.reload();
                }}
              >
                <RotateCcw size={14} aria-hidden="true" />
                Reload window
              </button>
              <button type="button" className="btn btn-quiet" onClick={() => this.setState({ error: null })}>
                Try to continue
              </button>
            </div>
            <span className="crash-note">
              <AlertTriangle size={13} aria-hidden="true" />
              If this repeats, include the message above in a bug report.
            </span>
          </div>
        </main>
      );
    }
    return this.props.children;
  }
}
