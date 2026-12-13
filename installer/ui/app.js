(function () {
  const tauri = window.__TAURI__;
  const isTauri = Boolean(tauri && tauri.core && typeof tauri.core.invoke === "function");

  const INSTALL_STEPS = [
    { id: "welcome", label: "Welcome" },
    { id: "options", label: "Options" },
    { id: "installing", label: "Installing" },
    { id: "done", label: "Done" },
  ];

  const UNINSTALL_STEPS = [
    { id: "confirm", label: "Confirm" },
    { id: "removing", label: "Removing" },
    { id: "done", label: "Done" },
  ];

  const INSTALL_MILESTONES = [
    "Preparing files",
    "Copying Exeki External to your PC",
    "Setting up shortcuts",
    "Finishing up",
  ];

  const UNINSTALL_MILESTONES = [
    "Checking open windows",
    "Removing shortcuts",
    "Removing Exeki External files",
  ];

  const state = {
    mode: "install", // "install" | "uninstall"
    screen: "welcome", // install: welcome | options | running | installing | error | done
                       // uninstall: confirm | running | removing | error | done
    version: "1.0.0",
    publisher: "FrekiDev",
    defaultInstallDir: "C:\\Users\\User\\AppData\\Local\\Exeki External",
    installDir: "C:\\Users\\User\\AppData\\Local\\Exeki External",
    estimatedSizeBytes: 50 * 1024 * 1024,
    hasPayload: true,
    desktopShortcut: true,
    startMenu: true,
    launchAfter: true,
    removeUserData: false,
    progressPercent: 0,
    stageIndex: 0,
    statusMessage: "Preparing files...",
    errorMessage: "",
    errorTechnical: "",
    pendingAction: "install", // "install" | "uninstall"
    busy: false,
    returnScreenAfterRunning: "welcome",
  };

  function invoke(cmd, args) {
    if (isTauri) {
      return tauri.core.invoke(cmd, args);
    }
    return mockInvoke(cmd, args);
  }

  function mockInvoke(cmd, args) {
    switch (cmd) {
      case "get_installer_info": {
        const params = new URLSearchParams(window.location.search);
        const uninstall = params.get("mode") === "uninstall";
        return Promise.resolve({
          mode: uninstall ? "uninstall" : "install",
          version: "1.0.0",
          publisher: "FrekiDev",
          defaultInstallDir: "C:\\Users\\User\\AppData\\Local\\Exeki External",
          existingInstallDir: "C:\\Users\\User\\AppData\\Local\\Exeki External",
          estimatedSizeBytes: 48 * 1024 * 1024,
          hasPayload: true,
        });
      }
      case "pick_install_folder":
        return Promise.resolve(state.installDir);
      case "check_app_running":
        return Promise.resolve(false);
      case "close_running_app":
        return Promise.resolve();
      case "start_install":
        return new Promise((resolve) => {
          const steps = [
            { percent: 15, stageIndex: 0, message: "Preparing files..." },
            { percent: 55, stageIndex: 1, message: "Copying Exeki External to your PC..." },
            { percent: 88, stageIndex: 2, message: "Setting up shortcuts..." },
            { percent: 100, stageIndex: 3, message: "Finishing up..." },
          ];
          let i = 0;
          const timer = setInterval(() => {
            if (i < steps.length) {
              const step = steps[i++];
              state.progressPercent = step.percent;
              state.stageIndex = step.stageIndex;
              state.statusMessage = step.message;
              render();
            } else {
              clearInterval(timer);
              resolve();
            }
          }, 420);
        });
      case "start_uninstall":
        return new Promise((resolve) => {
          const steps = [
            { percent: 25, stageIndex: 0, message: "Checking open windows..." },
            { percent: 60, stageIndex: 1, message: "Removing shortcuts..." },
            { percent: 100, stageIndex: 2, message: "Removing Exeki External files..." },
          ];
          let i = 0;
          const timer = setInterval(() => {
            if (i < steps.length) {
              const step = steps[i++];
              state.progressPercent = step.percent;
              state.stageIndex = step.stageIndex;
              state.statusMessage = step.message;
              render();
            } else {
              clearInterval(timer);
              resolve();
            }
          }, 380);
        });
      case "launch_installed_app":
        return Promise.resolve();
      default:
        return Promise.resolve(null);
    }
  }

  function formatMegabytes(bytes) {
    if (!bytes || bytes <= 0) return "~48 MB";
    const mb = Math.max(1, Math.round(bytes / (1024 * 1024)));
    return `~${mb} MB`;
  }

  function escapeHtml(text) {
    const div = document.createElement("div");
    div.textContent = String(text ?? "");
    return div.innerHTML;
  }

  function activeRailIndex() {
    if (state.mode === "uninstall") {
      if (state.screen === "removing") return 1;
      if (state.screen === "done") return 2;
      return 0;
    }
    if (state.screen === "options") return 1;
    if (state.screen === "installing" || state.screen === "error") return 2;
    if (state.screen === "running") return state.returnScreenAfterRunning === "options" ? 1 : 0;
    if (state.screen === "done") return 3;
    return 0;
  }

  function renderRail() {
    const list = document.getElementById("stepList");
    const steps = state.mode === "uninstall" ? UNINSTALL_STEPS : INSTALL_STEPS;
    const activeIdx = activeRailIndex();

    list.innerHTML = steps
      .map((step, index) => {
        const isDone = index < activeIdx || (state.screen === "done" && index === steps.length - 1);
        const isActive = index === activeIdx && state.screen !== "done";
        const cls = isDone ? "is-done" : isActive ? "is-active" : "";
        const badge = isDone ? "✓" : `0${index + 1}`;
        return `
          <li class="step-item ${cls}">
            <span class="step-badge">${badge}</span>
            <span>${escapeHtml(step.label)}</span>
          </li>`;
      })
      .join("");

    document.getElementById("railVersion").textContent = `Version ${state.version}`;
    document.getElementById("railPublisher").textContent = state.publisher;
    document.getElementById("titlebarMode").textContent = state.mode === "uninstall" ? "Uninstall" : "Setup";
    document.getElementById("btnClose").disabled = state.screen === "installing" || state.screen === "removing";
  }

  function renderWelcome() {
    const sizeText = formatMegabytes(state.estimatedSizeBytes);
    return `
      <div class="stage-body">
        <div class="status-pill">
          <span class="teal-dot" aria-hidden="true"></span>
          <span>Ready to install · Version ${escapeHtml(state.version)}</span>
        </div>
        <div>
          <h1 class="stage-title">Install Exeki External</h1>
          <p class="stage-copy" style="margin-top:6px">
            This will set up Exeki External on your PC. It only takes a few seconds and doesn't require administrator permissions.
          </p>
        </div>
        <div class="info-grid">
          <div class="info-card">
            <span class="info-label">Space needed</span>
            <span class="info-value">${escapeHtml(sizeText)}</span>
          </div>
          <div class="info-card">
            <span class="info-label">Created by</span>
            <span class="info-value">${escapeHtml(state.publisher)}</span>
          </div>
        </div>
        <p class="quiet-note">Installs to your personal apps folder so the rest of your PC stays untouched.</p>
      </div>
      <div class="stage-footer">
        <button type="button" class="btn btn-secondary" id="btnCustomize">Change folder &amp; shortcuts</button>
        <div class="footer-right">
          <button type="button" class="btn btn-primary" id="btnQuickInstall">Install Now</button>
        </div>
      </div>`;
  }

  function renderOptions() {
    const modified = state.installDir.trim().toLowerCase() !== state.defaultInstallDir.trim().toLowerCase();
    return `
      <div class="stage-body">
        <div>
          <h1 class="stage-title stage-title-sm">Choose where to install</h1>
          <p class="stage-copy" style="margin-top:4px">Pick a folder and choose where you'd like shortcuts.</p>
        </div>

        <div class="field-group">
          <div class="field-header">
            <label class="field-label" for="installPathInput">Install folder</label>
            ${modified ? '<button type="button" class="link-btn" id="btnResetPath">Reset to default</button>' : ""}
          </div>
          <div class="path-row">
            <input id="installPathInput" class="text-input" type="text" value="${escapeHtml(state.installDir)}" spellcheck="false" />
            <button type="button" class="btn btn-secondary" id="btnBrowse">Browse...</button>
          </div>
        </div>

        <div class="field-group">
          <span class="field-label">Shortcuts</span>
          <div class="check-stack">
            <label class="check-card">
              <input type="checkbox" id="chkDesktop" ${state.desktopShortcut ? "checked" : ""} />
              <span>
                <span class="check-title">Desktop shortcut</span>
                <span class="check-hint">Put an icon on your desktop</span>
              </span>
            </label>
            <label class="check-card">
              <input type="checkbox" id="chkStartMenu" ${state.startMenu ? "checked" : ""} />
              <span>
                <span class="check-title">Start Menu</span>
                <span class="check-hint">Find Exeki External easily in Windows Search</span>
              </span>
            </label>
          </div>
        </div>
      </div>
      <div class="stage-footer">
        <button type="button" class="btn btn-quiet" id="btnBackWelcome">← Back</button>
        <div class="footer-right">
          <button type="button" class="btn btn-primary" id="btnStartCustomInstall">Install Exeki External</button>
        </div>
      </div>`;
  }

  function renderRunningPrompt() {
    const actionWord = state.pendingAction === "uninstall" ? "uninstall" : "setup";
    return `
      <div class="stage-body">
        <div class="state-icon is-warning" aria-hidden="true">!</div>
        <div>
          <h1 class="stage-title stage-title-sm">Exeki External is currently open</h1>
          <p class="stage-copy" style="margin-top:6px">
            Please close Exeki External so ${actionWord} can finish safely without leaving old files behind.
          </p>
        </div>
      </div>
      <div class="stage-footer">
        <button type="button" class="btn btn-quiet" id="btnRunningBack">← Back</button>
        <div class="footer-right">
          <button type="button" class="btn btn-primary" id="btnCloseRunning" ${state.busy ? "disabled" : ""}>
            ${state.busy ? "Closing..." : "Close App & Continue"}
          </button>
        </div>
      </div>`;
  }

  function renderProgress(isUninstall) {
    const milestones = isUninstall ? UNINSTALL_MILESTONES : INSTALL_MILESTONES;
    const title = isUninstall ? "Removing Exeki External" : "Installing Exeki External";
    const pct = Math.max(0, Math.min(100, Math.round(state.progressPercent)));

    return `
      <div class="stage-body">
        <div class="progress-head">
          <div>
            <h1 class="stage-title stage-title-sm">${title}</h1>
            <p class="stage-copy" style="margin-top:4px">${escapeHtml(state.statusMessage)}</p>
          </div>
          <span class="progress-pct">${pct}%</span>
        </div>

        <div class="progress-track" role="progressbar" aria-valuemin="0" aria-valuemax="100" aria-valuenow="${pct}">
          <div class="progress-fill" style="width:${pct}%"></div>
        </div>

        <ul class="milestone-list">
          ${milestones
            .map((label, idx) => {
              const isDone = idx < state.stageIndex || pct >= 100;
              const isActive = idx === state.stageIndex && pct < 100;
              const cls = isDone ? "is-done" : isActive ? "is-active" : "";
              const icon = isDone ? "✓" : isActive ? "●" : "·";
              return `
                <li class="milestone-row ${cls}">
                  <span class="milestone-icon" aria-hidden="true">${icon}</span>
                  <span>${escapeHtml(label)}</span>
                </li>`;
            })
            .join("")}
        </ul>
      </div>
      <div class="stage-footer">
        <span class="quiet-note">Please wait a moment...</span>
      </div>`;
  }

  function renderError() {
    const canChangeFolder = state.mode === "install";
    return `
      <div class="stage-body">
        <div class="state-icon is-error" aria-hidden="true">×</div>
        <div>
          <h1 class="stage-title stage-title-sm">Something got in the way</h1>
          <p class="stage-copy" style="margin-top:6px">${escapeHtml(state.errorMessage)}</p>
        </div>
        ${state.errorTechnical ? `
          <details class="error-details">
            <summary>Show technical details</summary>
            <pre>${escapeHtml(state.errorTechnical)}</pre>
          </details>` : ""}
      </div>
      <div class="stage-footer">
        ${canChangeFolder ? '<button type="button" class="btn btn-secondary" id="btnErrorFolder">Choose Another Folder</button>' : "<span></span>"}
        <div class="footer-right">
          <button type="button" class="btn btn-primary" id="btnRetry">Try Again</button>
        </div>
      </div>`;
  }

  function renderInstallDone() {
    return `
      <div class="stage-body">
        <div class="state-icon is-success" aria-hidden="true">✓</div>
        <div>
          <h1 class="stage-title">You're all set!</h1>
          <p class="stage-copy" style="margin-top:6px">
            Exeki External has been installed on your PC and is ready to use.
          </p>
        </div>
        <label class="check-card">
          <input type="checkbox" id="chkLaunchAfter" ${state.launchAfter ? "checked" : ""} />
          <span>
            <span class="check-title">Open Exeki External when I click Finish</span>
            <span class="check-hint">Start using your workspace right away</span>
          </span>
        </label>
      </div>
      <div class="stage-footer">
        <span class="quiet-note">Installed for your account · ${escapeHtml(state.publisher)}</span>
        <div class="footer-right">
          <button type="button" class="btn btn-primary" id="btnFinishInstall">
            ${state.launchAfter ? "Finish & Open" : "Finish"}
          </button>
        </div>
      </div>`;
  }

  function renderUninstallConfirm() {
    return `
      <div class="stage-body">
        <div class="status-pill">
          <span class="teal-dot" aria-hidden="true"></span>
          <span>Version ${escapeHtml(state.version)} · By ${escapeHtml(state.publisher)}</span>
        </div>
        <div>
          <h1 class="stage-title">Remove Exeki External?</h1>
          <p class="stage-copy" style="margin-top:6px">
            This removes Exeki External and its shortcuts from your PC. Your own script folders won't be touched.
          </p>
        </div>
        <label class="check-card">
          <input type="checkbox" id="chkRemoveUserData" ${state.removeUserData ? "checked" : ""} />
          <span>
            <span class="check-title">Also remove saved settings and recent folder history</span>
            <span class="check-hint">Leave unchecked if you plan to reinstall later</span>
          </span>
        </label>
      </div>
      <div class="stage-footer">
        <button type="button" class="btn btn-secondary" id="btnCancelUninstall">Cancel</button>
        <div class="footer-right">
          <button type="button" class="btn btn-danger" id="btnConfirmUninstall">Uninstall</button>
        </div>
      </div>`;
  }

  function renderUninstallDone() {
    return `
      <div class="stage-body">
        <div class="state-icon is-success" aria-hidden="true">✓</div>
        <div>
          <h1 class="stage-title">Exeki External was removed</h1>
          <p class="stage-copy" style="margin-top:6px">
            The app and its shortcuts have been removed from your PC. You can close this window now.
          </p>
        </div>
      </div>
      <div class="stage-footer">
        <span class="quiet-note">Thank you for trying Exeki External</span>
        <div class="footer-right">
          <button type="button" class="btn btn-primary" id="btnCloseAfterUninstall">Close</button>
        </div>
      </div>`;
  }

  function render() {
    renderRail();
    const stage = document.getElementById("stageContainer");

    if (state.mode === "uninstall") {
      if (state.screen === "confirm") stage.innerHTML = renderUninstallConfirm();
      else if (state.screen === "running") stage.innerHTML = renderRunningPrompt();
      else if (state.screen === "removing") stage.innerHTML = renderProgress(true);
      else if (state.screen === "error") stage.innerHTML = renderError();
      else stage.innerHTML = renderUninstallDone();
    } else {
      if (state.screen === "welcome") stage.innerHTML = renderWelcome();
      else if (state.screen === "options") stage.innerHTML = renderOptions();
      else if (state.screen === "running") stage.innerHTML = renderRunningPrompt();
      else if (state.screen === "installing") stage.innerHTML = renderProgress(false);
      else if (state.screen === "error") stage.innerHTML = renderError();
      else stage.innerHTML = renderInstallDone();
    }

    bindHandlers();
  }

  function friendlyErrorFromRaw(raw) {
    const text = String(raw || "Setup could not finish.");
    const lower = text.toLowerCase();
    if (lower.includes("access is denied") || lower.includes("permission") || lower.includes("read-only")) {
      return {
        friendly: "Windows wouldn't let setup write to that folder. Try choosing a folder inside your user directory.",
        technical: text,
      };
    }
    if (lower.includes("in use") || lower.includes("being used by another process") || lower.includes("sharing violation")) {
      return {
        friendly: "One of the app files is still open in the background. Close Exeki External and try again.",
        technical: text,
      };
    }
    if (lower.includes("space") || lower.includes("disk full")) {
      return {
        friendly: "There isn't enough free disk space in that folder.",
        technical: text,
      };
    }
    return {
      friendly: text,
      technical: "",
    };
  }

  async function beginInstallFlow(fromScreen) {
    state.pendingAction = "install";
    state.returnScreenAfterRunning = fromScreen;
    try {
      const running = await invoke("check_app_running");
      if (running) {
        state.screen = "running";
        render();
        return;
      }
    } catch {
      // Ignore check failure and proceed to install attempt
    }
    await runInstall();
  }

  async function runInstall() {
    state.screen = "installing";
    state.progressPercent = 5;
    state.stageIndex = 0;
    state.statusMessage = "Preparing files...";
    state.errorMessage = "";
    state.errorTechnical = "";
    render();

    try {
      await invoke("start_install", {
        installDir: state.installDir.trim() || state.defaultInstallDir,
        desktopShortcut: state.desktopShortcut,
        startMenu: state.startMenu,
      });
      state.progressPercent = 100;
      state.stageIndex = 3;
      state.screen = "done";
      render();
    } catch (err) {
      const mapped = friendlyErrorFromRaw(err);
      state.errorMessage = mapped.friendly;
      state.errorTechnical = mapped.technical;
      state.screen = "error";
      render();
    }
  }

  async function beginUninstallFlow() {
    state.pendingAction = "uninstall";
    state.returnScreenAfterRunning = "confirm";
    try {
      const running = await invoke("check_app_running");
      if (running) {
        state.screen = "running";
        render();
        return;
      }
    } catch {
      // Proceed
    }
    await runUninstall();
  }

  async function runUninstall() {
    state.screen = "removing";
    state.progressPercent = 10;
    state.stageIndex = 0;
    state.statusMessage = "Checking open windows...";
    state.errorMessage = "";
    state.errorTechnical = "";
    render();

    try {
      await invoke("start_uninstall", {
        removeUserData: state.removeUserData,
      });
      state.progressPercent = 100;
      state.stageIndex = 2;
      state.screen = "done";
      render();
    } catch (err) {
      const mapped = friendlyErrorFromRaw(err);
      state.errorMessage = mapped.friendly;
      state.errorTechnical = mapped.technical;
      state.screen = "error";
      render();
    }
  }

  async function closeWindow() {
    if (isTauri && tauri.window) {
      try {
        await tauri.window.getCurrentWindow().close();
        return;
      } catch {
        // Fallback below
      }
    }
    window.close();
  }

  async function minimizeWindow() {
    if (isTauri && tauri.window) {
      try {
        await tauri.window.getCurrentWindow().minimize();
      } catch {
        // No-op in preview
      }
    }
  }

  function bindHandlers() {
    const byId = (id) => document.getElementById(id);

    if (byId("btnCustomize")) {
      byId("btnCustomize").addEventListener("click", () => {
        state.screen = "options";
        render();
      });
    }
    if (byId("btnQuickInstall")) {
      byId("btnQuickInstall").addEventListener("click", () => beginInstallFlow("welcome"));
    }
    if (byId("btnBackWelcome")) {
      byId("btnBackWelcome").addEventListener("click", () => {
        state.screen = "welcome";
        render();
      });
    }
    if (byId("installPathInput")) {
      byId("installPathInput").addEventListener("input", (e) => {
        state.installDir = e.target.value;
      });
    }
    if (byId("btnResetPath")) {
      byId("btnResetPath").addEventListener("click", () => {
        state.installDir = state.defaultInstallDir;
        render();
      });
    }
    if (byId("btnBrowse")) {
      byId("btnBrowse").addEventListener("click", async () => {
        try {
          const picked = await invoke("pick_install_folder", { currentDir: state.installDir });
          if (picked) {
            state.installDir = picked;
            render();
          }
        } catch {
          // User cancelled or picker unavailable
        }
      });
    }
    if (byId("chkDesktop")) {
      byId("chkDesktop").addEventListener("change", (e) => {
        state.desktopShortcut = e.target.checked;
      });
    }
    if (byId("chkStartMenu")) {
      byId("chkStartMenu").addEventListener("change", (e) => {
        state.startMenu = e.target.checked;
      });
    }
    if (byId("btnStartCustomInstall")) {
      byId("btnStartCustomInstall").addEventListener("click", () => beginInstallFlow("options"));
    }
    if (byId("btnRunningBack")) {
      byId("btnRunningBack").addEventListener("click", () => {
        state.screen = state.returnScreenAfterRunning;
        render();
      });
    }
    if (byId("btnCloseRunning")) {
      byId("btnCloseRunning").addEventListener("click", async () => {
        state.busy = true;
        render();
        try {
          await invoke("close_running_app");
          state.busy = false;
          if (state.pendingAction === "uninstall") await runUninstall();
          else await runInstall();
        } catch (err) {
          state.busy = false;
          const mapped = friendlyErrorFromRaw(err);
          state.errorMessage = mapped.friendly;
          state.errorTechnical = mapped.technical;
          state.screen = "error";
          render();
        }
      });
    }
    if (byId("btnErrorFolder")) {
      byId("btnErrorFolder").addEventListener("click", () => {
        state.screen = "options";
        render();
      });
    }
    if (byId("btnRetry")) {
      byId("btnRetry").addEventListener("click", () => {
        if (state.mode === "uninstall") beginUninstallFlow();
        else beginInstallFlow("options");
      });
    }
    if (byId("chkLaunchAfter")) {
      byId("chkLaunchAfter").addEventListener("change", (e) => {
        state.launchAfter = e.target.checked;
        const btn = byId("btnFinishInstall");
        if (btn) btn.textContent = state.launchAfter ? "Finish & Open" : "Finish";
      });
    }
    if (byId("btnFinishInstall")) {
      byId("btnFinishInstall").addEventListener("click", async () => {
        if (state.launchAfter) {
          try {
            await invoke("launch_installed_app", { installDir: state.installDir });
          } catch {
            // Best-effort launch
          }
        }
        await closeWindow();
      });
    }
    if (byId("chkRemoveUserData")) {
      byId("chkRemoveUserData").addEventListener("change", (e) => {
        state.removeUserData = e.target.checked;
      });
    }
    if (byId("btnCancelUninstall")) {
      byId("btnCancelUninstall").addEventListener("click", closeWindow);
    }
    if (byId("btnConfirmUninstall")) {
      byId("btnConfirmUninstall").addEventListener("click", beginUninstallFlow);
    }
    if (byId("btnCloseAfterUninstall")) {
      byId("btnCloseAfterUninstall").addEventListener("click", closeWindow);
    }
  }

  async function init() {
    document.getElementById("btnMinimize").addEventListener("click", minimizeWindow);
    document.getElementById("btnClose").addEventListener("click", () => {
      if (state.screen === "installing" || state.screen === "removing") return;
      closeWindow();
    });

    if (isTauri && tauri.event && typeof tauri.event.listen === "function") {
      await tauri.event.listen("install-progress", (event) => {
        const payload = event.payload || {};
        if (typeof payload.percent === "number") state.progressPercent = payload.percent;
        if (typeof payload.stageIndex === "number") state.stageIndex = payload.stageIndex;
        if (typeof payload.message === "string") state.statusMessage = payload.message;
        if (state.screen === "installing") render();
      });
      await tauri.event.listen("uninstall-progress", (event) => {
        const payload = event.payload || {};
        if (typeof payload.percent === "number") state.progressPercent = payload.percent;
        if (typeof payload.stageIndex === "number") state.stageIndex = payload.stageIndex;
        if (typeof payload.message === "string") state.statusMessage = payload.message;
        if (state.screen === "removing") render();
      });
    }

    try {
      const info = await invoke("get_installer_info");
      if (info) {
        state.mode = info.mode === "uninstall" ? "uninstall" : "install";
        state.version = info.version || "1.0.0";
        state.publisher = info.publisher || "FrekiDev";
        state.defaultInstallDir = info.defaultInstallDir || state.defaultInstallDir;
        state.installDir = info.existingInstallDir || state.defaultInstallDir;
        state.estimatedSizeBytes = info.estimatedSizeBytes || state.estimatedSizeBytes;
        state.hasPayload = info.hasPayload !== false;
        state.screen = state.mode === "uninstall" ? "confirm" : "welcome";
        document.title = state.mode === "uninstall" ? "Uninstall Exeki External" : "Exeki External Setup";
      }
    } catch {
      // Keep safe defaults
    }

    render();
  }

  init();
})();
