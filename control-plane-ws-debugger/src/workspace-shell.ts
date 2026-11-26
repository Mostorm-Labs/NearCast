import { settingDefinitions } from "./control-console-model";

type ShellIcon = 'appWindow' | 'plug' | 'unplug' | 'send' | 'refresh' | 'eye' | 'copy' | 'erase' | 'terminal' | 'list' | 'activity';

/** Layout only; transport, identities and command ownership stay in main/state. */
export function workspaceMarkup(options: {
  endpoint: string; eventMasks: string; icon: (name: ShellIcon) => string; filters: string;
}): string {
  const { endpoint, eventMasks, icon, filters } = options;
  return `<main class="app-shell"><section class="debug-window">
    <header class="app-header">
      <nav class="workspace-tabs" role="tablist" aria-label="Workspaces">
        <button id="receiverTab" data-workspace="receiver" role="tab" aria-controls="receiverWorkspace" aria-selected="true" tabindex="0">${icon('appWindow')}<span>Receiver</span></button>
        <button id="protocolTab" data-workspace="protocol" role="tab" aria-controls="protocolWorkspace" aria-selected="false" tabindex="-1">${icon('terminal')}<span>Protocol Lab</span> <span id="trafficCount" class="tab-count">0</span></button>
        <button id="toolsTab" data-workspace="tools" role="tab" aria-controls="toolsWorkspace" aria-selected="false" tabindex="-1">${icon('list')}<span>Tools</span></button>
        <button id="diagnosticsTab" data-workspace="diagnostics" role="tab" aria-controls="diagnosticsWorkspace" aria-selected="false" tabindex="-1">${icon('activity')}<span>Diagnostics</span></button>
      </nav>
      <div class="connection-summary" role="status">
        <span class="status-dot" id="statusDot"></span>
        <div>
          <strong id="statusText">Disconnected</strong>
          <span id="statusDetail">AXTP WebSocket JSON</span>
          <span id="debuggerVersion" hidden></span>
        </div>
      </div>
    </header>
    <section class="connect-strip" aria-label="Connection controls">
      <label class="endpoint-field" for="endpointInput">Endpoint</label><input id="endpointInput" list="recentEndpoints" spellcheck="false" value="${endpoint}" placeholder="ws://receiver-ip:7020/" /><datalist id="recentEndpoints"></datalist>
      <button class="primary-action" id="connectButton">${icon('plug')}<span>Connect</span></button>
      <button class="secondary-action" id="disconnectButton" disabled>${icon('unplug')}<span>Disconnect</span></button>
      <details id="connectionOptions" class="connection-options"><summary>Options</summary><div class="connection-popover">
        <strong>Connection options</strong><p>Event masks and seed apply on the next connection.</p>
        <label class="field"><span>Event masks</span><input id="eventMasksInput" spellcheck="false" value="${eventMasks}" /></label>
        <label class="field"><span>Identify seed</span><input id="seedInput" type="number" min="0" step="1" value="1" /></label>
        <details><summary>Identify frame preview</summary><pre id="identifyPreview"></pre></details>
      </div></details>
    </section>
    <section id="receiverWorkspace" class="workspace receiver-workspace" data-workspace-panel="receiver" role="tabpanel" aria-labelledby="receiverTab" tabindex="0">
      <section id="operatorConsole" class="operator-console" aria-label="Receiver control console"></section>
    </section>
    <section id="toolsWorkspace" class="workspace tools-workspace" data-workspace-panel="tools" role="tabpanel" aria-labelledby="toolsTab" tabindex="0" hidden></section>
    <section id="diagnosticsWorkspace" class="workspace tools-workspace" data-workspace-panel="diagnostics" role="tabpanel" aria-labelledby="diagnosticsTab" tabindex="0" hidden></section>
    <section id="protocolWorkspace" class="workspace protocol-workspace" data-workspace-panel="protocol" role="tabpanel" aria-labelledby="protocolTab" tabindex="0" hidden>
      <div class="protocol-grid">
        <aside class="panel template-panel" aria-labelledby="templatesHeading">
          <div class="panel-header"><h2 id="templatesHeading">${icon('list')}Templates</h2><span class="subtle">Prepare only</span></div>
          <label class="search-field"><span class="sr-only">Search templates</span><input id="templateSearch" type="search" placeholder="Method or keyword…" /></label>
          <div class="template-groups" id="templateGroups"></div>
        </aside>
        <section class="panel composer-panel" aria-labelledby="composerHeading">
          <div class="panel-header"><h2 id="composerHeading">${icon('terminal')}Compose request</h2><button class="text-action" id="newRequestButton">New</button></div>
          <nav class="editor-tabs" role="tablist" aria-label="Request format"><button id="requestEditorTab" data-editor="request" role="tab" aria-controls="requestEditor" aria-selected="true" tabindex="0">Method + Params</button><button id="rawEditorTab" data-editor="raw" role="tab" aria-controls="rawEditor" aria-selected="false" tabindex="-1">Raw AXTP</button></nav>
          <section id="requestEditor" class="editor-pane" data-editor-panel="request" role="tabpanel" aria-labelledby="requestEditorTab">
            <p id="editorHint" class="editor-hint">Enter any method and JSON object. Templates fill the editor; nothing is sent until Send.</p>
            <label class="field"><span>Method</span><input id="methodInput" spellcheck="false" value="cast.getStatus" placeholder="cast.getStatus or a custom method" /></label>
            <div class="editor-label"><label for="paramsInput">Params · JSON object</label><div><button class="text-action" id="formatRequestButton">Format</button><button class="text-action" id="loadRawButton">Copy to Raw</button></div></div>
            <textarea class="code-editor" id="paramsInput" spellcheck="false" aria-label="Request parameters">{}</textarea>
            <details class="unified-controls"><summary>Exact target &amp; command helpers</summary><div class="helper-content">
              <div class="unified-toolbar"><strong>Unified control</strong><button class="icon-button" id="refreshUnifiedButton" title="Refresh capabilities and atomic state" disabled>${icon('refresh')}</button><button class="icon-button" id="queryOperationButton" title="Query original command outcome" disabled>${icon('eye')}</button></div>
              <p id="unifiedStatus">Connect to read capabilities.</p><p id="webcastBackendStatus">WebCast backend: awaiting capabilities.</p>
              <label class="field"><span>Exact presentation target</span><select id="targetSelect" disabled><option value="">No fresh target</option></select></label>
              <label class="field"><span>Setting field</span><select id="settingFieldSelect">${settingDefinitions.map(({key})=>`<option>${key}</option>`).join('')}</select></label>
              <label class="field"><span>Value · JSON</span><input id="settingValueInput" spellcheck="false" value='"grid"' /></label>
              <label class="persist-field"><input id="persistSettingInput" type="checkbox" /> Persist this field</label><button class="secondary-action" id="prepareSettingButton" disabled>Prepare setting request</button>
              <small>Prepares identity, fences and revisions. Review before Send. Startup settings never restart the receiver.</small>
            </div></details>
            <details class="request-preview"><summary>Outgoing frame preview</summary><pre id="requestPreview"></pre></details>
            <div class="send-bar"><span>Ctrl + Enter</span><button class="primary-action" id="sendEditedButton" disabled>${icon('send')}<span>Send request</span></button></div>
          </section>
          <section id="rawEditor" class="editor-pane" data-editor-panel="raw" role="tabpanel" aria-labelledby="rawEditorTab" hidden>
            <p class="editor-hint">Full AXTP envelope. Sent exactly as entered, including IDs and sid. Use for custom frames and invalid-input probes.</p>
            <div class="editor-label"><label for="rawInput">Raw JSON</label><button class="text-action" id="formatRawButton">Format</button></div>
            <textarea class="code-editor" id="rawInput" spellcheck="false" aria-label="Raw AXTP frame"></textarea>
            <div class="send-bar"><span>Ctrl + Enter</span><button class="primary-action" id="sendRawButton" disabled>${icon('terminal')}<span>Send Raw JSON</span></button></div>
          </section>
          <p id="editorFeedback" class="editor-feedback" role="status" aria-live="polite"></p>
          <section id="credentialQueryResult" class="credential-query-result" hidden aria-label="Sensitive pairing code result"><strong id="credentialQueryTitle">Current pairing code</strong><p>Shown here because you requested secret material. Traffic, copy and export logs remain redacted. Values refresh on code changes.</p><pre id="credentialQueryJson" tabindex="0"></pre></section>
        </section>
        <section class="panel traffic-panel" aria-labelledby="trafficHeading">
          <div class="panel-header"><h2 id="trafficHeading">${icon('activity')}Traffic</h2><div class="toolbar"><button class="icon-button" id="copyLogsButton" title="Copy filtered messages" aria-label="Copy filtered messages">${icon('copy')}</button><button class="icon-button" id="clearLogsButton" title="Clear local traffic" aria-label="Clear local traffic">${icon('erase')}</button></div></div>
          <div class="metrics"><span>Requests <strong id="requestMetric">0</strong></span><span>Events <strong id="eventMetric">0</strong></span><span>Failures <strong id="failureMetric">0</strong></span></div>
          <div class="filter-row" role="tablist" aria-label="Log filters">${filters}</div>
          <div class="traffic-options"><label class="search-field"><span class="sr-only">Search traffic</span><input id="logSearch" type="search" placeholder="Method, event, request ID…" /></label><label class="follow-field"><input id="followLatestInput" type="checkbox" checked /> Follow latest</label></div>
          <div class="log-list" id="logList" aria-label="Traffic messages"></div>
          <section class="inspector-panel" aria-label="Traffic inspector">
            <div class="inspector-header"><nav class="inspector-tabs" aria-label="Inspect"><button data-inspector="payload" aria-pressed="true">Selected message</button><button data-inspector="state" aria-pressed="false">Receiver state</button></nav><button class="icon-button" id="copySelectedButton" title="Copy selected payload" aria-label="Copy selected payload" disabled>${icon('copy')}</button></div>
            <div class="selected-view" id="selectedView" data-inspector-panel="payload"><div class="empty-state">Select a message to inspect its complete JSON.</div></div>
            <div class="state-view" data-inspector-panel="state" hidden><pre id="unifiedStateView">No snapshot.</pre></div>
          </section>
          <div class="traffic-footer"><span id="trafficSummary">0 messages · newest first · limit 600</span><span id="pendingSummary">0 pending</span></div>
        </section>
      </div>
    </section>
  </section></main>`;
}

export function wireTabNavigation(
  root: ParentNode,
  selector: string,
  key: string,
  activate: (value: string) => void,
  vertical = false,
): void {
  const buttons = [...root.querySelectorAll<HTMLButtonElement>(selector)];
  buttons.forEach((button, index) => {
    button.addEventListener("click", () => activate(button.dataset[key]!));
    button.addEventListener("keydown", event => {
      let next: number;
      if (event.key === "Home") next = 0;
      else if (event.key === "End") next = buttons.length - 1;
      else if (event.key === "ArrowRight" || (vertical && event.key === "ArrowDown")) next = (index + 1) % buttons.length;
      else if (event.key === "ArrowLeft" || (vertical && event.key === "ArrowUp")) next = (index + buttons.length - 1) % buttons.length;
      else return;
      event.preventDefault();
      activate(buttons[next].dataset[key]!);
      buttons[next].focus();
    });
  });
}

/** Accessible tab navigation without rebuilding any editor or connection state. */
export function selectTab(root: ParentNode, buttonSelector: string, panelSelector: string, key: string, value: string): void {
  root.querySelectorAll<HTMLButtonElement>(buttonSelector).forEach(button=>{
    const selected=button.dataset[key]===value;
    button.setAttribute('aria-selected',String(selected));button.tabIndex=selected?0:-1;
  });
  root.querySelectorAll<HTMLElement>(panelSelector).forEach(panel=>panel.hidden=panel.dataset[`${key}Panel`]!==value);
}
