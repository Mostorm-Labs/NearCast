type Data = Record<string, unknown>;
type AssetKind = "msi" | "zip";
type Artifact = { name: string; checksum: string; hasChecksum: boolean; onDisk?: boolean };
type Release = { version: string; state: string; type: string; id: string; date: string; msi: Artifact; zip: Artifact };
type VersionTarget = { version: string; channel: string; updateId: string };

const text = (value: unknown): string => typeof value === "string" ? value : typeof value === "number" ? String(value) : "";
const record = (value: unknown): Data => value && typeof value === "object" && !Array.isArray(value) ? value as Data : {};
const versionKey = (value: string): string => value.trim().replace(/^v/i, "");
const folderKey = (value: string): string => value.trim().replaceAll("/", "\\").replace(/\\+$/, "").toLowerCase();
const fileName = (path: string): string => path.split(/[/\\]/).at(-1) ?? "";
const channelName = (value: string): string => value ? value[0].toUpperCase() + value.slice(1) : "Unknown";
const identity = (release: Release): string => JSON.stringify([release.version, release.state, release.id]);

export const releaseCatalogMarkup = `
  <div class="release-query">
    <label>Channel<select data-tool-input="channel"><option value="all">All</option><option value="release">Release</option>
      <option value="beta">Beta</option><option value="alpha">Alpha</option></select></label>
    <label>List limit<input data-tool-input="listLimit" type="number" min="1" max="1000" value="100" required></label>
    <label>Filter results<input data-release-filter type="search" placeholder="Version, state, or package" autocomplete="off"></label>
    <label class="tools-check"><input type="checkbox" data-tool-input="useSystemProxy" checked> Use system proxy</label>
  </div>
  <div class="release-list">
    <table aria-label="Available versions">
      <thead><tr><th scope="col">Version</th><th scope="col">State</th><th scope="col">Type</th><th scope="col">Published</th><th scope="col">MSI</th><th scope="col">Script tools</th><th scope="col">Local receiver</th></tr></thead>
      <tbody data-release-rows></tbody>
    </table>
  </div>
  <p class="source-note" data-release-count role="status">Query versions to load the catalog.</p>
  `;

function toRelease(value: unknown): Release {
  const row = record(value);
  return {
    version: text(row.version), state: text(row.state).toLowerCase(), type: text(row.type), id: text(row.updateId), date: text(row.publishedAt),
    msi: { name: text(row.msiName), checksum: text(row.msiSha256Name), hasChecksum: row.hasMsiSha256 === true,
      onDisk: typeof row.msiOnDisk === "boolean" ? row.msiOnDisk : undefined },
    zip: { name: text(row.zipName), checksum: text(row.sha256Name), hasChecksum: row.hasSha256 === true,
      onDisk: typeof row.zipOnDisk === "boolean" ? row.zipOnDisk : undefined }
  };
}

export class ReleaseCatalog {
  private releases: Release[] = [];
  private queried = false;
  private selected?: Release;
  private installed = "";
  private running: string[] = [];
  private inspectedDirectory = "";
  private readonly verified = new Map<string, string>();
  private readonly rows: HTMLTableSectionElement;
  private readonly version: HTMLInputElement;
  private readonly channel: HTMLSelectElement;
  private readonly directory: HTMLInputElement;
  private readonly filter: HTMLInputElement;
  private readonly details: HTMLElement;

  constructor(private readonly root: HTMLElement, private readonly selectionChanged: () => void) {
    this.rows = root.querySelector("[data-release-rows]")!;
    this.version = root.querySelector('[data-tool-input="version"]')!;
    this.channel = root.querySelector('[data-tool-input="channel"]')!;
    this.directory = root.querySelector('[data-tool-input="directory"]')!;
    this.filter = root.querySelector("[data-release-filter]")!;
    this.details = root.querySelector("[data-release-details]")!;
    this.filter.addEventListener("input", () => this.render());
    this.version.addEventListener("input", () => {
      this.select(this.singleMatch());
    });
    this.channel.addEventListener("change", () => {
      if (this.selected && this.channel.value !== "all" && this.channel.value !== this.selected.state) {
        this.version.value = "";
        this.select();
      } else if (!this.selected) {
        this.select(this.singleMatch());
      }
      this.render();
    });
    root.querySelector<HTMLButtonElement>("[data-release-latest]")!.addEventListener("click", () => {
      this.version.value = "";
      this.select();
    });
    this.rows.addEventListener("click", event => {
      const row = (event.target as Element).closest<HTMLTableRowElement>("tr[data-release-index]");
      const release = row && this.releases[Number(row.dataset.releaseIndex)];
      if (row && release && !row.querySelector("button")?.matches(":disabled")) {
        this.version.value = release.version;
        this.select(release);
      }
    });
    this.render();
  }

  get target(): VersionTarget {
    const state = this.selected?.state;
    return {
      version: this.version.value.trim(),
      channel: state && ["alpha", "beta", "release"].includes(state) ? state : this.channel.value,
      updateId: this.selected?.id ?? "",
    };
  }

  missingArtifact(kind: AssetKind): boolean {
    return !!this.selected && (!this.selected[kind].name || !this.selected[kind].hasChecksum);
  }

  get ambiguous(): boolean {
    return !this.selected && this.matches().length > 1;
  }

  update(versions: unknown[], directory: string): void {
    this.releases = versions.map(toRelease).filter(release => !!release.version);
    this.queried = true;
    this.inspectedDirectory = folderKey(directory);
    // A fresh listing can confirm existence. Download results are the only
    // evidence that a file currently matches a specific release.
    this.verified.clear();
    const selected = this.selected;
    this.selected = selected ? this.releases.find(release => identity(release) === identity(selected)) ?? selected : this.singleMatch();
    this.render();
    this.selectionChanged();
  }

  updateReceiver(local: Data): void {
    this.installed = versionKey(text(local.version));
    this.running = Array.isArray(local.running) ? local.running.map(row => versionKey(text(record(row).version))).filter(Boolean) : [];
    this.render();
  }

  clearInstalled(): void {
    this.installed = "";
    this.render();
  }

  refreshFiles(): void {
    this.render();
  }

  noteDownload(kind: AssetKind, result: Data, directory: string): void {
    const path = text(result[kind === "msi" ? "msiPath" : "zipPath"]);
    const name = fileName(path);
    const version = versionKey(text(result.version));
    const id = text(result.updateId);
    const verified = kind === "msi" ? result.sha256Matched === true : result.success === true && /^[a-f0-9]{64}$/i.test(text(result.sha256));
    if (!name || !version) return;
    const key = this.artifactKey(kind, name, path.slice(0, -name.length) || directory);
    const candidates = this.releases.filter(release => versionKey(release.version) === version &&
      release[kind].name.toLowerCase() === name.toLowerCase() && (!id || id === release.id));
    if (verified && candidates.length === 1) this.verified.set(key, identity(candidates[0]));
    else this.verified.delete(key);
    this.render();
  }

  private artifactKey(kind: AssetKind, name: string, directory: string): string {
    return JSON.stringify([folderKey(directory), kind, name.toLowerCase()]);
  }

  private matches(): Release[] {
    const value = versionKey(this.version.value);
    return this.releases.filter(release => versionKey(release.version) === value &&
      (this.channel.value === "all" || this.channel.value === release.state));
  }

  private singleMatch(): Release | undefined {
    const choices = this.matches();
    return choices.length === 1 ? choices[0] : undefined;
  }

  private select(release?: Release): void {
    this.selected = release;
    this.renderSelection();
    this.selectionChanged();
  }

  private fileStatus(release: Release, kind: AssetKind): string {
    const directory = this.directory.value;
    if (this.verified.get(this.artifactKey(kind, release[kind].name, directory)) === identity(release)) return "Verified this session";
    if (folderKey(directory) !== this.inspectedDirectory || release[kind].onDisk === undefined) return "Local status unchecked";
    return release[kind].onDisk ? "On disk · unverified" : "Not downloaded";
  }

  private localStatus(release: Release): string {
    const version = versionKey(release.version);
    const status = [];
    if (version === this.installed) status.push("Installed version");
    if (this.running.includes(version)) status.push("Running version");
    return status.join(" · ");
  }

  private render(): void {
    const filter = this.filter.value.trim().toLowerCase();
    const filtered = this.releases.map((release, index) => ({ release, index })).filter(({ release }) =>
      (this.channel.value === "all" || release.state === this.channel.value) &&
      [release.version, release.state, release.type, release.msi.name, release.zip.name].join(" ").toLowerCase().includes(filter));
    const rows = filtered.map(({ release, index }) => {
      const row = document.createElement("tr");
      row.dataset.releaseIndex = String(index);
      const versionCell = row.insertCell();
      const button = document.createElement("button");
      button.type = "button";
      button.className = "release-select";
      button.textContent = release.version;
      versionCell.append(button);
      if (release.id) {
        const id = document.createElement("small");
        id.className = "release-muted";
        id.textContent = "#" + release.id;
        versionCell.append(id);
      }
      const badge = document.createElement("span");
      badge.className = "release-state";
      badge.dataset.state = release.state;
      badge.textContent = channelName(release.state);
      row.insertCell().append(badge);
      row.insertCell().textContent = release.type || "—";
      const dateCell = row.insertCell();
      const date = new Date(release.date);
      dateCell.textContent = !release.date ? "—" : Number.isNaN(date.valueOf()) ? release.date : date.toLocaleDateString();
      if (release.date) dateCell.title = Number.isNaN(date.valueOf()) ? release.date : date.toLocaleString();
      for (const kind of ["msi", "zip"] as const) {
        const item = release[kind];
        const cell = row.insertCell();
        if (!item.name) {
          cell.textContent = "Not published";
          cell.className = "release-muted";
          continue;
        }
        const name = document.createElement("span");
        name.className = "release-filename";
        name.textContent = item.name;
        name.title = item.name;
        const checksum = document.createElement("small");
        checksum.textContent = item.hasChecksum ? "SHA256 available" : "SHA256 missing";
        checksum.className = item.hasChecksum ? "release-muted" : "release-warning";
        const status = document.createElement("small");
        status.textContent = this.fileStatus(release, kind);
        status.className = status.textContent === "Verified this session" ? "release-verified" : "release-muted";
        cell.append(name, checksum, status);
      }
      row.insertCell().textContent = this.localStatus(release) || "—";
      return row;
    });
    const count = this.root.querySelector<HTMLElement>("[data-release-count]")!;
    count.hidden = rows.length === 0;
    count.textContent = `${rows.length} of ${this.releases.length} versions`;
    this.rows.replaceChildren(...rows);
    if (rows.length === 0) {
      const empty = this.rows.insertRow().insertCell();
      empty.colSpan = 7;
      empty.className = "release-empty";
      empty.textContent = this.queried ? "No versions match these filters." : "Query versions to load the catalog.";
    }
    this.renderSelection();
  }

  private renderSelection(): void {
    this.rows.querySelectorAll<HTMLTableRowElement>("tr[data-release-index]").forEach(row => {
      const selected = this.releases[Number(row.dataset.releaseIndex)] === this.selected;
      row.dataset.selected = String(selected);
      row.querySelector("button")!.setAttribute("aria-pressed", String(selected));
    });
    this.details.replaceChildren();
    if (!this.selected) {
      this.details.textContent = this.ambiguous ? "Multiple releases match this version. Select a row to choose the exact release." :
        this.version.value.trim() ? "Matching version will be resolved when the action starts." : "Select a row to see its files and local status.";
      return;
    }
    const release = this.selected;
    if (!this.releases.includes(release)) {
      this.details.textContent = "This selection is outside the current results. Query again to check its availability.";
    }
    const facts = document.createElement("dl");
    facts.className = "release-facts";
    const append = (label: string, value: string) => {
      const name = document.createElement("dt");
      name.textContent = label;
      const description = document.createElement("dd");
      description.textContent = value;
      facts.append(name, description);
    };
    append("Release", [release.version, channelName(release.state), release.type].filter(Boolean).join(" · "));
    if (release.id) append("Update ID", release.id);
    if (release.date) append("Published", release.date);
    for (const [kind, label] of [["msi", "MSI"], ["zip", "Script tools"]] as const) {
      const item = release[kind];
      append(label, item.name ? [item.name, item.hasChecksum ? item.checksum || "SHA256 available" : "SHA256 missing", this.fileStatus(release, kind)].join("\n") : "Not published");
    }
    const local = this.localStatus(release);
    if (local) append("Local receiver", local);
    this.details.append(facts);
  }
}
