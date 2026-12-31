(function () {
    "use strict";

    document.documentElement.classList.toggle("console", /Nintendo/.test(navigator.userAgent));

    const state = {
        route: "home",
        volumeId: "sd",
        path: "/",
        volumes: [],
        entries: [],
        canCreate: false,
        uploading: false,
        listStatus: "loading",
        sort: "name",
        descending: false,
        truncated: false,
        selected: new Set(),
    };

    const els = {
        home: document.getElementById("home"),
        homeRefresh: document.getElementById("home-refresh"),
        volumeCount: document.getElementById("volume-count"),
        volumes: document.getElementById("volumes"),
        explorer: document.getElementById("explorer"),
        rootLink: document.getElementById("root-link"),
        rootIcon: document.getElementById("root-icon"),
        rootLabel: document.getElementById("root-label"),
        mount: document.getElementById("mount"),
        volume: document.getElementById("volume"),
        volumeLabel: document.getElementById("volume-label"),
        freeSpace: document.getElementById("free-space"),
        meter: document.getElementById("meter"),
        count: document.getElementById("count"),
        readOnly: document.getElementById("read-only"),
        details: document.getElementById("details"),
        edit: document.getElementById("edit"),
        name: document.getElementById("name"),
        path: document.getElementById("path"),
        segments: document.getElementById("segments"),
        theme: document.getElementById("theme"),
        truncated: document.getElementById("truncated"),
        up: document.getElementById("up"),
        search: document.getElementById("search"),
        refresh: document.getElementById("refresh"),
        newFolder: document.getElementById("new-folder"),
        uploadInput: document.getElementById("upload-input"),
        uploadButton: document.getElementById("upload-button"),
        dropHint: document.getElementById("drop-hint"),
        dropLabel: document.getElementById("drop-label"),
        dropFolder: document.getElementById("drop-folder"),
        list: document.getElementById("list"),
        selectAll: document.getElementById("select-all"),
        selection: document.getElementById("selection"),
        selectRest: document.getElementById("select-rest"),
        picker: document.getElementById("move-picker"),
        folders: document.getElementById("folders"),
        moveUp: document.getElementById("move-up"),
        moveHere: document.getElementById("move-here"),
        moveNote: document.getElementById("move-note"),
        batch: document.getElementById("batch"),
        viewer: document.getElementById("viewer"),
        status: document.getElementById("status"),
        progress: document.getElementById("progress"),
        progressBar: document.getElementById("progress-bar"),
        progressLabel: document.getElementById("progress-label"),
    };

    let statusTimer;
    let routeRequest = 0;
    let viewerRequest = 0;
    let pickerRequest = 0;
    let lastChecked = null;

    function setStatus(message, isError) {
        clearTimeout(statusTimer);
        els.status.textContent = message || "";
        els.status.classList.toggle("error", Boolean(isError));
        if (message && !isError) {
            statusTimer = setTimeout(() => setStatus(""), 3500);
        }
    }

    function formatBytes(value) {
        if (typeof value !== "number" || !isFinite(value)) {
            return "—";
        }
        const units = ["B", "KiB", "MiB", "GiB", "TiB"];
        let size = value;
        let unit = 0;
        while (size >= 1024 && unit < units.length - 1) {
            size /= 1024;
            unit += 1;
        }
        const digits = unit === 0 ? 0 : size >= 100 ? 0 : size >= 10 ? 1 : 2;
        return size.toFixed(digits) + " " + units[unit];
    }

    function encodePath(path) {
        return encodeURIComponent(path);
    }

    function joinPath(dir, name) {
        return dir === "/" ? "/" + name : dir + "/" + name;
    }

    function parentPath(path) {
        if (path === "/") {
            return "/";
        }
        const index = path.lastIndexOf("/");
        return index <= 0 ? "/" : path.slice(0, index);
    }

    // Keep query building manual so spaces stay %20 for the C decoder.
    function apiUrl(endpoint, params) {
        const pairs = [];
        for (const key of Object.keys(params)) {
            const value = params[key];
            if (value === undefined || value === null) continue;
            pairs.push(encodeURIComponent(key) + "=" + encodeURIComponent(String(value)));
        }
        return pairs.length ? endpoint + "?" + pairs.join("&") : endpoint;
    }

    function listUrl(volumeId, path) {
        return apiUrl("/api/list", { volume: volumeId, path: path });
    }

    function downloadUrl(volumeId, path) {
        return apiUrl("/api/download", { volume: volumeId, path: path });
    }

    function archiveUrl(volumeId, path, check) {
        return apiUrl("/api/archive", { volume: volumeId, path: path, check: check ? "1" : undefined });
    }

    function textUrl(volumeId, path) {
        return apiUrl("/api/text", { volume: volumeId, path: path });
    }

    async function fetchChecked(url, options) {
        const response = await fetch(url, options);
        if (response.ok) return response;

        const payload = await response.json().catch(() => null);
        const error = new Error(payload?.error?.message || `Request failed (${response.status})`);
        error.status = response.status;
        error.code = payload?.error?.code || "";
        throw error;
    }

    async function fetchJson(url, options) {
        const response = await fetchChecked(url, options);
        const text = await response.text();
        return text ? JSON.parse(text) : null;
    }

    const shortDate = new Intl.DateTimeFormat("en-GB", {
        day: "2-digit", month: "short", year: "numeric", hour: "2-digit", minute: "2-digit",
    });
    const fullDate = new Intl.DateTimeFormat("en-GB", {
        dateStyle: "medium", timeStyle: "long",
    });

    function formatTime(seconds, detailed = false) {
        const date = new Date(seconds * 1000);
        if (!Number.isFinite(seconds) || !Number.isFinite(date.getTime())) {
            return detailed ? "Unavailable" : "—";
        }
        return (detailed ? fullDate : shortDate).format(date);
    }

    function element(tag, className = "", text = "") {
        const item = document.createElement(tag);
        item.className = className;
        item.textContent = text;
        return item;
    }

    function entryKind(entry) {
        if (entry.type === "dir") return "dir";
        if (/\.nso$/i.test(entry.name)) return "nso";
        if (/\.nro$/i.test(entry.name)) return "nro";
        return "file";
    }

    function icon(kind) {
        const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
        svg.setAttribute("class", "icon icon-" + kind);
        svg.setAttribute("aria-hidden", "true");
        const use = document.createElementNS("http://www.w3.org/2000/svg", "use");
        use.setAttribute("href", "#i-" + kind);
        svg.appendChild(use);
        return svg;
    }

    // The console serves plain HTTP, where browsers don't expose navigator.clipboard.
    function copyText(text) {
        const focused = document.activeElement;
        const field = element("textarea", "copy-source");
        field.value = text;
        field.readOnly = true;
        // A modal dialog makes everything outside it impossible to select.
        (document.querySelector("dialog[open]") || document.body).append(field);
        field.select();
        const copied = document.execCommand("copy");
        field.remove();
        focused?.focus({ preventScroll: true });
        return copied;
    }

    function copyPath(button, path) {
        if (!copyText(path)) {
            window.prompt("Copy this path:", path);
            return;
        }
        const use = button.querySelector("use");
        use.setAttribute("href", "#i-check");
        button.classList.add("copied");
        clearTimeout(button.copiedTimer);
        button.copiedTimer = setTimeout(() => {
            use.setAttribute("href", "#i-link");
            button.classList.remove("copied");
        }, 1500);
    }

    function copyButton(name, path) {
        const button = element("button", "quiet copy");
        button.type = "button";
        button.title = "Copy path of " + name;
        button.setAttribute("aria-label", button.title);
        button.append(icon("link"));
        button.onclick = () => copyPath(button, path);
        return button;
    }

    function volumeInfo(volumeId) {
        return state.volumes.find(item => item.id === volumeId) || null;
    }

    function volumeLabel(volumeId) {
        const volume = volumeInfo(volumeId);
        if (volume?.label) return volume.label;
        if (volumeId === "sd") return "SD card";
        if (volumeId === "save") return "Game saves";
        if (volumeId === "internal") return "Internal (USER)";
        if (volumeId === "system") return "System (BIS)";
        if (volumeId === "content-sys") return "Content (System)";
        if (volumeId === "content-user") return "Content (User)";
        return volumeId;
    }

    function isSaveVolume(volumeId) {
        return volumeId === "save";
    }

    // All read-only filesystem volumes share the chip icon; saves and SD differ.
    function volumeIconKind(volumeId) {
        if (volumeId === "save") return "save";
        if (volumeId === "sd") return "sd";
        return "internal";
    }

    function isSaveIndex() {
        return isSaveVolume(state.volumeId) && parentPath(state.path) === "/";
    }

    function volumeIsReadOnly(volumeId) {
        const volume = volumeInfo(volumeId);
        return Boolean(volume && volume.writable === false);
    }

    function entryCanWrite(entry) {
        return state.route === "volume" &&
            !volumeIsReadOnly(state.volumeId) && Boolean(entry.canWrite);
    }

    function routeHash(volumeId, path) {
        const encoded = encodePath(path);
        // Historical SD links stay path-only (#%2F etc.).
        if (volumeId === "sd") return "#" + encoded;
        return "#" + volumeId + ":" + encoded;
    }

    function parseRouteFromHash(hash) {
        let decoded;
        try {
            decoded = decodeURIComponent(hash.slice(1));
        } catch (_) {
            return { kind: "home" };
        }
        const match = /^(?:(sd|save|internal|system|content-sys|content-user):)?(\/.*)$/.exec(decoded);
        if (!match) return { kind: "home" };
        return { kind: "volume", volumeId: match[1] || "sd", path: match[2] };
    }

    function updateWriteControls() {
        const save = isSaveVolume(state.volumeId);
        const readOnly = volumeIsReadOnly(state.volumeId);
        const canCreate = !readOnly && state.canCreate;
        const browsingIndex = isSaveIndex();
        els.explorer.classList.toggle("save-volume", save);
        els.explorer.classList.toggle("save-index", browsingIndex);
        els.newFolder.disabled = !canCreate;
        els.uploadButton.disabled = !canCreate || state.uploading;
        if (els.uploadButton.disabled) els.dropHint.hidden = true;
        els.newFolder.hidden = els.uploadButton.hidden = readOnly || browsingIndex;
        els.readOnly.hidden = save || state.listStatus !== "ready" || canCreate;
    }

    function renderHeader() {
        if (state.route === "home") {
            els.volumeLabel.textContent = "Storage";
            if (!state.volumes.length) {
                els.volume.textContent = "Loading…";
            } else {
                const ready = state.volumes.filter(item => item.state === "ready").length;
                els.volume.textContent = `${ready} of ${state.volumes.length} available`;
            }
            els.meter.hidden = true;
            return;
        }

        const volume = volumeInfo(state.volumeId);
        els.volumeLabel.textContent = volume?.label || volumeLabel(state.volumeId);
        els.meter.hidden = true;
        if (volumeIsReadOnly(state.volumeId)) {
            // A read-only volume still reports capacity when the backend has it.
            if (volume?.state === "ready" && Number.isFinite(volume.freeBytes) &&
                volume.totalBytes > 0) {
                els.volume.textContent =
                    formatBytes(volume.freeBytes) + " free of " + formatBytes(volume.totalBytes) + " · Read-only";
                const percentFree = Math.min(100, Math.max(0, 100 * volume.freeBytes / volume.totalBytes));
                els.freeSpace.style.width = percentFree + "%";
                els.meter.title = percentFree.toFixed(1) + "% free";
                els.meter.hidden = false;
            } else {
                els.volume.textContent = volume?.state === "unavailable" ? "Unavailable" : "Read-only";
            }
            return;
        }
        if (isSaveVolume(state.volumeId)) {
            // Listing a save uses a read-only mount. Write access is checked on each edit.
            if (state.listStatus === "loading") els.volume.textContent = "Loading…";
            else if (state.listStatus === "error") els.volume.textContent = "Unavailable";
            else els.volume.textContent = state.canCreate ? "Editing enabled" : "Read-only";
            return;
        }
        if (volume?.state === "ready") {
            els.volume.textContent = formatBytes(volume.freeBytes) + " free of " + formatBytes(volume.totalBytes);
            if (Number.isFinite(volume.freeBytes) && volume.totalBytes > 0) {
                const percentFree = Math.min(100, Math.max(0, 100 * volume.freeBytes / volume.totalBytes));
                els.freeSpace.style.width = percentFree + "%";
                els.meter.title = percentFree.toFixed(1) + "% free";
                els.meter.hidden = false;
            }
        } else if (volume?.state === "capacity_unavailable") {
            els.volume.textContent = "Capacity unavailable";
        } else if (volume?.inserted === false) {
            els.volume.textContent = "No card inserted";
        } else if (volume) {
            els.volume.textContent = "Unavailable";
        } else {
            els.volume.textContent = "Loading…";
        }
    }

    function renderPath() {
        const volumeId = state.volumeId;
        const save = isSaveVolume(volumeId);
        const atRoot = state.path === "/";
        const backLabel = atRoot ? "Back to storage locations" : "Parent folder";
        els.up.hidden = false;
        els.up.setAttribute("aria-label", backLabel);
        els.up.title = backLabel;

        els.rootLabel.textContent = volumeLabel(volumeId);
        els.mount.textContent = volumeId + ":/";
        els.rootLink.href = routeHash(volumeId, "/");
        els.rootLink.title = volumeId + ":/";
        els.rootLink.removeAttribute("aria-current");
        const iconKind = volumeIconKind(volumeId);
        els.rootIcon.setAttribute("class", "icon icon-volume icon-" + iconKind);
        const use = els.rootIcon.querySelector("use");
        if (use) use.setAttribute("href", "#i-" + iconKind);

        els.segments.replaceChildren();
        let path = "/";
        const parts = state.path.split("/").filter(Boolean);
        if (parts.length > 1) els.segments.append(icon("next"), element("a", "folded short", "…"));
        for (const [index, part] of parts.entries()) {
            path = joinPath(path, part);
            const profile = save && index === 1;
            const crumb = element("a", profile || part.length <= 8 ? "short" : "", profile ? part.slice(0, 6) + "…" + part.slice(-6) : part);
            if (profile) crumb.setAttribute("aria-label", part);
            crumb.href = routeHash(volumeId, path);
            crumb.title = volumeId + ":" + path;
            els.segments.append(icon("next"), crumb);
        }
        const current = parts.length ? els.segments.lastElementChild : els.rootLink;
        current.setAttribute("aria-current", "page");
        fitPath();
    }

    /* When the path is too long for the line, drops the volume labels,
       then folds the first folders into one "…" link. */
    function fitPath() {
        const overflows = () => els.segments.scrollWidth > els.segments.clientWidth;
        const folded = els.segments.querySelector(".folded");
        els.path.classList.remove("tight");
        if (folded) foldPath(folded, () => false);
        els.path.classList.toggle("tight", overflows());
        if (folded) foldPath(folded, overflows);
    }

    function foldPath(folded, overflows) {
        const show = (crumb, shown) => {
            crumb.hidden = !shown;
            crumb.previousElementSibling.toggleAttribute("hidden", !shown);
        };
        const crumbs = [...els.segments.querySelectorAll("a:not(.folded)")];
        for (const crumb of crumbs) show(crumb, true);
        show(folded, false);
        for (const crumb of crumbs.slice(0, -1)) {
            if (!overflows()) break;
            show(crumb, false);
            show(folded, true);
            folded.href = crumb.href;
            folded.title = crumb.title;
            folded.setAttribute("aria-label", crumb.title);
        }
    }

    function showTheme() {
        const dark = document.documentElement.classList.contains("dark");
        els.theme.setAttribute("aria-pressed", String(dark));
        els.theme.title = dark ? "Switch to light mode" : "Switch to dark mode";
    }

    function volumeStateText(volume) {
        if (volume.state === "ready") return "Ready";
        if (volume.state === "capacity_unavailable") return "Capacity unavailable";
        if (volume.inserted === false) return "No card inserted";
        return "Unavailable";
    }

    function volumeSizeText(volume) {
        if (volume.state !== "ready") return "—";
        if (typeof volume.freeBytes === "number" && isFinite(volume.freeBytes) &&
            typeof volume.totalBytes === "number" && isFinite(volume.totalBytes)) {
            return formatBytes(volume.freeBytes) + " free of " + formatBytes(volume.totalBytes);
        }
        return "—";
    }

    function volumeRow(volume) {
        const row = element("tr");
        const main = element("td", "entry");
        const name = element("a", "entry-name");
        name.href = routeHash(volume.id, "/");
        name.title = "Open " + (volume.label || volumeLabel(volume.id)) + " (" + volume.id + ":/)";
        name.append(icon(volumeIconKind(volume.id)),
            element("span", "filename", volume.id + ":/"));
        if (volume.state !== "ready") {
            const stateBadge = element("span", "badge");
            stateBadge.append(element("span", "", volumeStateText(volume)));
            name.append(stateBadge);
        }
        const cell = element("div", "name-cell");
        cell.append(name);
        main.append(cell);
        row.append(main, element("td", "size", volumeSizeText(volume)));
        const actions = element("td", "actions");
        const open = element("a", "quiet");
        open.href = name.href;
        open.title = name.title;
        open.setAttribute("aria-label", name.title);
        open.append(icon("next"));
        actions.append(open);
        row.append(actions);
        return row;
    }

    function homeMessageRow(text, isError = false) {
        const row = element("tr");
        const cell = element("td", "empty" + (isError ? " error" : ""), text);
        cell.colSpan = 3;
        row.append(cell);
        return row;
    }

    function renderHome() {
        els.volumeCount.textContent = state.volumes.length === 1 ? "1 volume" : `${state.volumes.length} volumes`;
        if (!state.volumes.length) {
            els.volumes.replaceChildren(homeMessageRow("No storage locations are available."));
            return;
        }
        els.volumes.replaceChildren(...state.volumes.map(volumeRow));
    }

    function renderHomeError(error) {
        const message = error?.message || "Cannot load storage locations.";
        setStatus(message, true);
        els.volumeCount.textContent = "";
        const row = homeMessageRow("", true);
        const cell = row.firstElementChild;
        const retry = element("button", "button", "Retry");
        retry.type = "button";
        retry.onclick = () => {
            setStatus("");
            refresh();
        };
        cell.append(element("p", "", message), retry);
        els.volumes.replaceChildren(row);
    }

    // The browser would save an error reply as the file, so check before downloading.
    async function downloadFolder(volumeId, path) {
        setStatus("Preparing the ZIP…");
        try {
            await fetchChecked(archiveUrl(volumeId, path, true));
        } catch (error) {
            setStatus(error.message || "Cannot download this folder.", true);
            return;
        }
        setStatus("");
        const link = element("a");
        link.href = archiveUrl(volumeId, path);
        link.download = "";
        document.body.append(link);
        link.click();
        link.remove();
    }

    function downloadLink(entry, withLabel) {
        const link = element("a", withLabel ? "button primary" : "quiet");
        const volumeId = state.volumeId;
        const path = joinPath(state.path, entry.name);
        link.title = "Download " + entry.name;
        if (entry.type === "dir") {
            link.title += " as a ZIP";
            link.href = archiveUrl(volumeId, path);
            link.onclick = event => {
                event.preventDefault();
                // The status line is hidden behind an open dialog.
                els.details.close();
                downloadFolder(volumeId, path);
            };
        } else {
            link.href = downloadUrl(volumeId, path);
            link.download = entry.name;
        }
        link.setAttribute("aria-label", link.title);
        link.append(icon("download"));
        if (withLabel) link.append("Download");
        return link;
    }

    async function openText(entry) {
        const request = ++viewerRequest;
        const volumeId = state.volumeId;
        const path = joinPath(state.path, entry.name);
        els.details.close();
        document.getElementById("viewer-title").replaceChildren(
            icon("file"), element("span", "", entry.name)
        );
        const meta = document.getElementById("viewer-meta");
        const content = document.getElementById("viewer-text");
        const download = document.getElementById("viewer-download");
        meta.textContent = "Loading…";
        meta.classList.remove("error");
        content.hidden = true;
        content.textContent = "";
        download.href = downloadUrl(volumeId, path);
        download.download = entry.name;
        download.title = "Download " + entry.name;
        els.viewer.showModal();
        try {
            const response = await fetchChecked(textUrl(volumeId, path));
            const text = await response.text();
            if (request !== viewerRequest || !els.viewer.open) return;
            if (!text) {
                meta.textContent = "This file is empty.";
                return;
            }
            const size = Number(response.headers.get("X-File-Size") ?? entry.size);
            meta.textContent = formatBytes(size);
            if (response.headers.get("X-Preview-Truncated") === "true") {
                const shown = Number(response.headers.get("Content-Length"));
                const limit = shown > 0 ? `First ${formatBytes(shown)} shown` : "Partial preview";
                meta.textContent += ` · ${limit}. Download to read the full file.`;
            }
            content.textContent = text;
            content.hidden = false;
            content.scrollTop = 0;
        } catch (error) {
            if (request !== viewerRequest || !els.viewer.open) return;
            if (error.code === "not_text") {
                entry.canView = false;
                els.viewer.close();
                showDetails(entry);
                return;
            }
            meta.textContent = error.message;
            meta.classList.add("error");
        }
    }

    function showDetails(entry) {
        const title = document.getElementById("entry-title");
        title.replaceChildren(icon(entryKind(entry)), element("span", "", entry.name));
        const properties = document.getElementById("properties");
        properties.replaceChildren();
        function property(label, value) {
            const detail = element("dd", "", value);
            properties.append(element("dt", "", label), detail);
            return detail;
        }
        const path = state.volumeId + ":" + joinPath(state.path, entry.name);
        property("Path", path).append(copyButton(entry.name, path));
        property("Type", entry.type === "dir" ? "Folder" : "File");
        if (entry.type === "file") property("Size", entry.size.toLocaleString("en") + " bytes");
        if (!isSaveVolume(state.volumeId)) {
            property("Modified", formatTime(entry.modified, true));
            property("Created", formatTime(entry.created, true));
            property("Accessed", formatTime(entry.accessed, true));
        }
        property("Access", entryCanWrite(entry) ? "Read and write" : "Read-only");

        const actions = document.getElementById("entry-actions");
        actions.replaceChildren();
        if (entryCanWrite(entry)) {
            const remove = element("button", "danger", "Delete");
            const rename = element("button", "", "Rename");
            const move = element("button", "", "Move");
            remove.onclick = () => deleteEntries([entry]);
            rename.onclick = () => renameEntry(entry);
            move.onclick = () => chooseDestination([entry]);
            actions.append(remove, rename, move);
        }
        if (entry.canView) {
            const view = element("button", "", "View");
            view.onclick = () => openText(entry);
            actions.append(view);
        }
        if (entry.canDownload) actions.append(downloadLink(entry, true));
        els.details.showModal();
    }

    function searchKey(text) {
        return text.normalize("NFD").replace(/\p{M}/gu, "").toLowerCase();
    }

    // Entries that match the search. Every word must appear, in any order.
    function visibleEntries() {
        const words = searchKey(els.search.value).split(/\s+/).filter(Boolean);
        if (!words.length) return state.entries;
        return state.entries.filter(entry => {
            const key = searchKey(entry.name + " " + (entry.title || ""));
            return words.every(word => key.includes(word));
        });
    }

    function applySearch() {
        if (state.listStatus !== "ready") return;
        // Never leave a hidden entry selected: it could be deleted unseen.
        const shown = new Set(visibleEntries().map(entry => entry.name));
        state.selected = new Set([...state.selected].filter(name => shown.has(name)));
        renderList();
    }

    function selectedEntries() {
        return state.entries.filter(entry => entryCanWrite(entry) && state.selected.has(entry.name));
    }

    function updateSelection() {
        const count = state.selected.size;
        const available = visibleEntries().filter(entry => entryCanWrite(entry)).length;
        els.selectAll.disabled = !available;
        els.selectAll.checked = count > 0 && count === available;
        els.selectAll.indeterminate = count > 0 && count < available;
        els.selection.hidden = !count;
        els.selectRest.hidden = count === available;
        document.getElementById("selected-count").textContent = count + " selected";
    }

    function selectItems(selected) {
        lastChecked = null;
        state.selected = selected;
        for (const box of els.list.querySelectorAll("input")) {
            box.checked = selected.has(box.value);
        }
        updateSelection();
    }

    function selectAll() {
        selectItems(new Set(visibleEntries().filter(entry => entryCanWrite(entry)).map(entry => entry.name)));
    }

    function selectionBox(entry) {
        const label = element("label", "check");
        const box = element("input");
        box.type = "checkbox";
        box.value = entry.name;
        box.setAttribute("aria-label", "Select " + entry.name);
        const writable = entryCanWrite(entry);
        box.disabled = !writable;
        box.checked = state.selected.has(entry.name);
        label.title = writable ? "Select " + entry.name : "Read-only";
        box.onclick = event => {
            // Use the visible order, not the order returned by the filesystem.
            let range = [box];
            if (event.shiftKey && lastChecked) {
                const boxes = Array.from(els.list.querySelectorAll("input:enabled"));
                const start = boxes.indexOf(lastChecked);
                const end = boxes.indexOf(box);
                range = boxes.slice(Math.min(start, end), Math.max(start, end) + 1);
            }
            for (const item of range) {
                item.checked = box.checked;
                if (box.checked) state.selected.add(item.value);
                else state.selected.delete(item.value);
            }
            lastChecked = box;
            updateSelection();
        };
        label.append(box);
        return label;
    }

    function entryRow(entry) {
        const row = element("tr");
        const main = element("td", "entry");
        const name = element("button", "entry-name");
        name.title = entry.name;
        const filename = element("span", "filename", entry.name);
        if (isSaveIndex() && state.path !== "/") {
            // On narrow screens, wrap between the two 64-bit words of the profile ID.
            filename.replaceChildren(entry.name.slice(0, 16), element("wbr"), entry.name.slice(16));
        }
        name.append(icon(entryKind(entry)), filename);
        name.onclick = () => {
            if (entry.type === "dir") navigate(state.volumeId, joinPath(state.path, entry.name));
            else if (entry.canView) openText(entry);
            else showDetails(entry);
        };
        if (!isSaveIndex() && !entryCanWrite(entry)) {
            const lock = element("span", "badge");
            lock.title = "Read-only";
            lock.append(icon("lock"), element("span", "", "Read-only"));
            name.append(lock);
        }
        const cell = element("div", "name-cell");
        if (!isSaveIndex()) cell.append(selectionBox(entry));
        cell.append(name);
        main.append(cell);
        row.append(main, element("td", "size", entry.type === "dir" ? "Folder" : formatBytes(entry.size)));
        for (const field of ["modified", "created"]) {
            const cell = element("td", field, formatTime(entry[field]));
            cell.title = formatTime(entry[field], true);
            row.append(cell);
        }
        const actions = element("td", "actions");
        actions.append(copyButton(entry.name, state.volumeId + ":" + joinPath(state.path, entry.name)));
        if (entry.canDownload) actions.append(downloadLink(entry, false));
        const more = element("button", "quiet");
        more.title = "Details and actions for " + entry.name;
        more.setAttribute("aria-label", more.title);
        more.setAttribute("aria-haspopup", "dialog");
        more.append(icon("more"));
        more.onclick = () => showDetails(entry);
        actions.append(more);
        row.append(actions);
        return row;
    }

    const names = new Intl.Collator("en", { numeric: true, sensitivity: "base" });
    function compareEntries(a, b) {
        if (a.type !== b.type) return a.type === "dir" ? -1 : 1;
        const field = state.sort;
        const direction = state.descending ? -1 : 1;
        if (field === "name") return direction * names.compare(a.name, b.name);
        // Missing dates stay last in either direction.
        if (a[field] == null || b[field] == null) {
            return Number(a[field] == null) - Number(b[field] == null);
        }
        return direction * (a[field] - b[field]);
    }

    function renderList() {
        const entries = [...visibleEntries()].sort(compareEntries);
        const folders = entries.filter(entry => entry.type === "dir").length;
        const files = entries.length - folders;
        els.count.textContent = `${folders} folder${folders === 1 ? "" : "s"} · ${files} file${files === 1 ? "" : "s"}` +
            (entries.length < state.entries.length ? ` · ${entries.length} of ${state.entries.length} shown` : "");
        els.truncated.hidden = !state.truncated;
        lastChecked = null;
        els.list.replaceChildren(...entries.map(entryRow));
        updateSelection();
        if (!entries.length) {
            const row = element("tr");
            const message = state.entries.length ? "Nothing here matches your search." : isSaveVolume(state.volumeId)
                ? (state.path === "/" ? "No game saves found." : "This folder is empty.")
                : "This folder is empty.";
            const cell = element("td", "empty", message);
            cell.colSpan = 5;
            row.append(cell);
            els.list.append(row);
        }
    }

    function renderListError(error) {
        els.truncated.hidden = true;
        const message = error?.message || "Cannot open this location.";
        const row = element("tr");
        const cell = element("td", "empty error", message + " Use the parent button to go back.");
        cell.colSpan = 5;
        row.append(cell);
        els.list.replaceChildren(row);
        updateSelection();
    }

    function showProgress(visible, label, fraction) {
        els.progress.hidden = !visible;
        if (!visible) {
            return;
        }
        els.progressLabel.textContent = label;
        els.progressBar.value = Math.max(0, Math.min(100, Math.round(fraction * 100)));
    }

    function uploadWithProgress(volumeId, file, destPath, overwrite, onProgress) {
        return new Promise(function (resolve, reject) {
            const request = new XMLHttpRequest();
            const url = apiUrl("/api/upload", {
                volume: volumeId,
                path: destPath,
                overwrite: overwrite ? "1" : "0",
            });
            request.open("POST", url);
            request.upload.onprogress = function (event) {
                if (event.lengthComputable) {
                    onProgress(event.loaded, event.total);
                }
            };
            request.onload = function () {
                let payload = null;
                try {
                    payload = JSON.parse(request.responseText);
                } catch (_) {
                    payload = null;
                }
                if (request.status >= 200 && request.status < 300) {
                    resolve(payload);
                    return;
                }
                const error = new Error(
                    payload && payload.error
                        ? payload.error.message
                        : "Upload failed (" + request.status + ")"
                );
                error.status = request.status;
                error.code = payload && payload.error ? payload.error.code : "";
                reject(error);
            };
            request.onerror = function () {
                reject(new Error("Network error during upload."));
            };
            request.onabort = function () {
                reject(new Error("Upload aborted."));
            };
            request.send(file);
        });
    }

    async function uploadOneWithRetry(volumeId, file, name, destPath, overwrite, index, total) {
        let allowOverwrite = overwrite;
        for (let attempt = 0; attempt < 2; attempt += 1) {
            try {
                await uploadWithProgress(volumeId, file, destPath, allowOverwrite, function (loaded, loadedTotal) {
                    const prefix = total > 1 ? "(" + (index + 1) + "/" + total + ") " : "";
                    showProgress(
                        true,
                        prefix + name + ": " + formatBytes(loaded) + " / " + formatBytes(loadedTotal),
                        loadedTotal ? loaded / loadedTotal : 0
                    );
                });
                return true;
            } catch (error) {
                if (!allowOverwrite && error.status === 409 && error.code === "exists" && attempt === 0) {
                    if (window.confirm('"' + name + '" already exists. Replace it?')) {
                        allowOverwrite = true;
                        continue;
                    }
                    return false;
                }
                throw error;
            }
        }
    }

    function canUpload() {
        return state.route === "volume" && !els.uploadButton.disabled && !document.querySelector("dialog[open]");
    }

    function pickedFiles(files) {
        return { folders: [], files: files.map(file => ({ path: file.name, file })), failures: [] };
    }

    // List dropped files and folders, each folder before its contents. Paths are relative.
    async function readDropped(entries) {
        const found = { folders: [], files: [], failures: [] };
        async function visit(entry, path) {
            try {
                if (entry.isFile) {
                    const file = await new Promise((resolve, reject) => entry.file(resolve, reject));
                    found.files.push({ path, file });
                    return;
                }
                found.folders.push(path);
                const reader = entry.createReader();
                // Each call returns only part of a large folder. An empty batch marks the end.
                for (;;) {
                    const batch = await new Promise((resolve, reject) => reader.readEntries(resolve, reject));
                    if (!batch.length) return;
                    for (const child of batch) await visit(child, path + "/" + child.name);
                }
            } catch (_) {
                found.failures.push(path + ": Cannot read it on this device.");
            }
        }
        for (const entry of entries) await visit(entry, entry.name);
        return found;
    }

    async function handleUploads(readItems) {
        if (!canUpload()) return;
        // Browsing elsewhere during the upload must not change where files land.
        const volumeId = state.volumeId;
        const destination = state.path;
        const existing = state.entries;
        state.uploading = true;
        updateWriteControls();
        try {
            const items = await readItems();
            if (items.folders.length || items.files.length || items.failures.length) {
                await uploadItems(volumeId, destination, existing, items);
            }
        } finally {
            state.uploading = false;
            showProgress(false);
            updateWriteControls();
        }
    }

    // Create a folder, or reuse the one already there. Returns the entries it contains.
    async function ensureFolder(volumeId, path) {
        try {
            await fetchJson(apiUrl("/api/folder", { volume: volumeId, path: path }), { method: "POST" });
            return [];
        } catch (error) {
            if (error.code !== "exists") throw error;
        }
        // Listing also fails when the existing entry is a file.
        return (await fetchJson(listUrl(volumeId, path))).entries;
    }

    function shortList(items, separator) {
        const shown = items.slice(0, 5);
        if (items.length > shown.length) shown.push(`and ${items.length - shown.length} more`);
        return shown.join(separator);
    }

    async function uploadItems(volumeId, destination, existing, { folders, files, failures }) {
        // Keys are relative folder paths; "" is the destination. Failed folders have no key.
        const contents = new Map([["", existing]]);
        const relativeParent = path => path.slice(0, Math.max(0, path.lastIndexOf("/")));
        for (const [index, folder] of folders.entries()) {
            if (!contents.has(relativeParent(folder))) continue;
            showProgress(true, "Creating folders: " + folder, index / folders.length);
            try {
                contents.set(folder, await ensureFolder(volumeId, joinPath(destination, folder)));
            } catch (error) {
                failures.push(folder + ": " + error.message);
            }
        }

        const ready = [];
        const conflicts = new Set();
        for (const item of files) {
            const siblings = contents.get(relativeParent(item.path));
            if (!siblings) continue;
            const current = siblings.find(entry => entry.name === item.file.name);
            if (current && current.type !== "file") {
                failures.push(item.path + ": Cannot replace a folder.");
                continue;
            }
            if (current) conflicts.add(item);
            ready.push(item);
        }
        const replace = conflicts.size > 0 && window.confirm(
            (conflicts.size === 1 ? "Replace this file?" : `Replace these ${conflicts.size} files?`) +
            "\n\n" + shortList([...conflicts].map(item => item.path), "\n") +
            (ready.length > conflicts.size ? "\n\nCancel uploads only the other files." : "")
        );
        const queue = ready.filter(item => replace || !conflicts.has(item));

        let uploaded = 0;
        for (const [index, item] of queue.entries()) {
            const { path, file } = item;
            try {
                if (await uploadOneWithRetry(volumeId, file, path, joinPath(destination, path),
                    conflicts.has(item), index, queue.length)) uploaded += 1;
            } catch (error) {
                failures.push(path + ": " + error.message);
            }
        }
        if (failures.length) {
            setStatus("Upload failed: " + shortList(failures, " · "), true);
        } else if (queue.length === 1 && uploaded) {
            setStatus("Uploaded " + queue[0].path + ".");
        } else if (folders.length && !files.length) {
            setStatus("Folders created. There were no files to upload.");
        } else if (uploaded) {
            setStatus(`Uploaded ${uploaded} file${uploaded === 1 ? "" : "s"}.`);
        }
        await refresh();
    }

    function showHome() {
        els.home.hidden = false;
        els.explorer.hidden = true;
        els.readOnly.hidden = true;
        els.volumeCount.textContent = "";
        els.volumes.replaceChildren(homeMessageRow("Loading storage locations…"));
        renderHeader();
    }

    function showExplorer() {
        els.home.hidden = true;
        els.explorer.hidden = false;
    }

    function prepareExplorerLoading() {
        els.truncated.hidden = true;
        els.list.replaceChildren();
        els.count.textContent = "Loading…";
        updateWriteControls();
        updateSelection();
    }

    async function loadPath(volumeId, path, request) {
        try {
            const listing = await fetchJson(listUrl(volumeId, path));
            if (request !== routeRequest) return;
            if (listing.volumeId !== volumeId || listing.path !== path) {
                throw new Error("The server returned a different location.");
            }
            state.listStatus = "ready";
            state.entries = Array.isArray(listing.entries) ? listing.entries : [];
            state.truncated = Boolean(listing.truncated);
            state.canCreate = Boolean(listing.canCreate);
            updateWriteControls();
            renderHeader();
            renderList();
        } catch (error) {
            if (request !== routeRequest) return;
            state.listStatus = "error";
            state.canCreate = false;
            updateWriteControls();
            renderHeader();
            els.count.textContent = "";
            renderListError(error);
            setStatus(error.message || "Cannot open this location.", true);
        }
    }

    async function loadVolumes(request) {
        let data;
        try {
            data = await fetchJson("/api/volumes");
        } catch (error) {
            if (request !== routeRequest) return;
            if (state.route === "home") {
                renderHomeError(error);
            }
            renderHeader();
            return;
        }
        if (request !== routeRequest) return;
        state.volumes = Array.isArray(data?.volumes) ? data.volumes : [];
        if (state.route === "home") {
            renderHome();
        } else if (state.route === "volume") {
            updateWriteControls();
            renderPath();
        }
        renderHeader();
    }

    async function showRoute(route) {
        const request = ++routeRequest;
        viewerRequest += 1;
        pickerRequest += 1;
        els.details.close();
        els.edit.close();
        els.picker.close();
        if (els.viewer.open) els.viewer.close();

        state.route = route.kind;
        state.volumeId = route.volumeId;
        state.path = route.path || "/";
        state.entries = [];
        state.canCreate = false;
        state.listStatus = "loading";
        if (isSaveVolume(state.volumeId) && (state.sort === "modified" || state.sort === "created")) {
            setSort("name", false);
        }
        state.truncated = false;
        state.selected.clear();
        if (route.kind === "home") {
            state.volumes = [];
            showHome();
            await loadVolumes(request);
            return;
        }
        showExplorer();
        prepareExplorerLoading();
        renderPath();
        renderHeader();
        await Promise.allSettled([
            loadVolumes(request),
            loadPath(state.volumeId, state.path, request),
        ]);
    }

    function navigate(volumeId, path) {
        window.location.hash = routeHash(volumeId, path);
    }

    async function refresh() {
        await showRoute(parseRouteFromHash(window.location.hash));
    }

    function ask(title, action, initialName = "", question = "", entries = []) {
        els.details.close();
        document.getElementById("edit-title").textContent = title;
        document.getElementById("question").textContent = question;
        document.getElementById("delete-list").replaceChildren(...entries.map(entry => {
            const item = element("li");
            item.append(icon(entryKind(entry)), element("span", "", entry.name));
            return item;
        }));
        const submit = document.getElementById("submit");
        submit.textContent = action;
        els.name.value = initialName;
        els.name.hidden = els.name.disabled = Boolean(question);
        els.edit.returnValue = "cancel";
        els.edit.showModal();
        if (!question) els.name.select();
        return new Promise(resolve => {
            els.edit.addEventListener("close", () => {
                const result = question ? true : els.name.value;
                resolve(els.edit.returnValue === "apply" ? result : null);
            }, { once: true });
        });
    }

    async function newFolder() {
        if (state.route !== "volume" || volumeIsReadOnly(state.volumeId) || !state.canCreate) {
            setStatus("This folder is read-only.", true);
            return;
        }
        const volumeId = state.volumeId;
        const folder = state.path;
        const name = await ask("New folder", "Create");
        if (!name) {
            return;
        }
        const target = joinPath(folder, name);
        try {
            await fetchJson(apiUrl("/api/folder", { volume: volumeId, path: target }), { method: "POST" });
            setStatus("Created " + name + ".");
            await refresh();
        } catch (error) {
            setStatus(error.message, true);
        }
    }

    async function renameEntry(entry) {
        if (!entryCanWrite(entry)) {
            setStatus("This entry is read-only.", true);
            return;
        }
        const volumeId = state.volumeId;
        const source = joinPath(state.path, entry.name);
        const name = await ask("Rename", "Rename", entry.name);
        if (!name || name === entry.name) {
            return;
        }
        try {
            await fetchJson(
                apiUrl("/api/rename", { volume: volumeId, path: source, name: name }),
                { method: "POST" }
            );
            setStatus("Renamed to " + name + ".");
            await refresh();
        } catch (error) {
            setStatus(error.message, true);
        }
    }

    function itemCount(entries) {
        return entries.length + (entries.length === 1 ? " item" : " items");
    }

    async function deleteEntries(entries) {
        if (!entries.length || entries.some(entry => !entryCanWrite(entry))) {
            setStatus("Selected entries are read-only.", true);
            return;
        }
        const volumeId = state.volumeId;
        const source = state.path;
        const warning = entries.some(entry => entry.type === "dir")
            ? "This will also delete everything inside the selected folders. This cannot be undone."
            : "This cannot be undone.";
        if (await ask("Delete " + itemCount(entries) + " permanently?", "Delete", "", warning, entries)) {
            await runBatch(volumeId, source, entries, null);
        }
    }

    function chooseDestination(entries) {
        if (state.route !== "volume" || volumeIsReadOnly(state.volumeId) || !entries.length) {
            return;
        }
        const volumeId = state.volumeId;
        const source = state.path;
        // A save move must stay below the same application and profile.
        const root = isSaveVolume(volumeId) ? source.split("/").slice(0, 3).join("/") : "/";
        els.details.close();
        document.getElementById("move-title").textContent = entries.length === 1
            ? `Move “${entries[0].name}”` : "Move " + itemCount(entries);
        els.picker.showModal();

        async function browse(path) {
            const request = ++pickerRequest;
            const atSource = path === source;
            const location = document.getElementById("move-path");
            location.textContent = volumeId + ":" + path;
            location.scrollTop = location.scrollHeight;
            els.moveUp.disabled = path === root;
            els.moveUp.onclick = () => browse(parentPath(path));
            els.moveHere.disabled = true;
            els.moveNote.textContent = "";
            els.folders.replaceChildren(element("p", "", "Loading…"));
            try {
                const listing = await fetchJson(listUrl(volumeId, path));
                if (!els.picker.open || request !== pickerRequest) return;
                const folders = listing.entries.filter(entry => entry.type === "dir");
                els.folders.replaceChildren();
                for (const folder of folders) {
                    const button = element("button");
                    const moving = atSource && entries.some(entry => entry.name === folder.name);
                    button.disabled = moving;
                    button.append(icon("dir"), element("span", "", folder.name), icon("next"));
                    button.onclick = () => browse(joinPath(path, folder.name));
                    els.folders.append(button);
                }
                if (!folders.length) els.folders.append(element("p", "", "No subfolders"));
                els.folders.scrollTop = 0;
                els.moveHere.disabled = atSource || !listing.canCreate;
                const existing = new Set(listing.entries.map(entry => entry.name));
                const conflicts = entries.filter(entry => existing.has(entry.name));
                if (atSource) {
                    els.moveNote.textContent = "Choose a different folder.";
                } else if (!listing.canCreate) {
                    els.moveNote.textContent = "This folder is read-only.";
                } else if (conflicts.length) {
                    els.moveNote.textContent = `Already here: ${conflicts.map(entry => entry.name).slice(0, 3).join(", ")}${conflicts.length > 3 ? "…" : ""}. Nothing will be replaced.`;
                } else {
                    els.moveNote.textContent = "Existing files and folders will not be replaced.";
                }
                if (listing.truncated) els.moveNote.textContent += " Only the first 512 entries were checked.";
                els.moveHere.onclick = () => {
                    els.picker.close();
                    runBatch(volumeId, source, entries, path);
                };
            } catch (error) {
                if (request === pickerRequest) els.folders.replaceChildren(element("p", "", error.message));
            }
        }
        browse(source);
    }

    // Snapshot the source before opening a dialog: even browser history changes
    // must not redirect a pending request to a different file of the same name.
    async function runBatch(volumeId, source, entries, destination) {
        const moving = destination !== null;
        const title = document.getElementById("batch-title");
        const progress = document.getElementById("batch-progress");
        const failures = document.getElementById("failures");
        const done = document.getElementById("batch-done");
        const failed = new Set();
        let skipped = 0;
        failures.replaceChildren();
        progress.max = entries.length;
        progress.value = 0;
        progress.hidden = false;
        done.hidden = true;
        els.batch.oncancel = event => event.preventDefault();
        els.batch.showModal();
        for (const entry of entries) {
            title.textContent = `${moving ? "Moving" : "Deleting"} ${progress.value + 1} of ${entries.length}`;
            const entryPath = joinPath(source, entry.name);
            try {
                if (moving) {
                    await fetchJson(
                        apiUrl("/api/move", {
                            volume: volumeId,
                            path: entryPath,
                            destination: destination,
                        }),
                        { method: "POST" }
                    );
                } else {
                    await fetchJson(
                        apiUrl("/api/file", { volume: volumeId, path: entryPath }),
                        { method: "DELETE" }
                    );
                }
            } catch (error) {
                failed.add(entry.name);
                failures.append(element("li", "", entry.name + ": " + error.message));
                // A lost response leaves the last operation uncertain. Don't
                // send more destructive requests or automatically retry it.
                if (!error.status || error.status === 503) {
                    skipped = entries.length - progress.value - 1;
                    if (skipped) failures.append(element("li", "", `${skipped} not attempted.`));
                    break;
                }
            }
            progress.value++;
        }
        const completed = entries.length - failed.size - skipped;
        const summary = `${moving ? "Moved" : "Deleted"} ${completed} of ${entries.length}`;
        await refresh();
        els.batch.oncancel = null;
        if (failed.size) {
            if (state.route === "volume" && state.volumeId === volumeId &&
                state.listStatus === "ready" && state.path === source) {
                const remaining = visibleEntries().filter(entry => entryCanWrite(entry) && failed.has(entry.name));
                selectItems(new Set(remaining.map(entry => entry.name)));
            }
            title.textContent = `${summary} · ${failed.size} failed`;
            progress.hidden = true;
            done.hidden = false;
            done.querySelector("button").focus();
        } else {
            els.batch.close();
            setStatus(summary + (moving ? ` to ${volumeId}:${destination}` : "") + ".");
        }
    }

    function setSort(field, descending) {
        state.sort = field;
        state.descending = descending;
        document.querySelector("[aria-sort]").removeAttribute("aria-sort");
        const button = document.querySelector(`[data-sort="${field}"]`);
        button.parentElement.setAttribute("aria-sort", descending ? "descending" : "ascending");
    }

    for (const button of document.querySelectorAll("[data-sort]")) {
        button.onclick = () => {
            const field = button.dataset.sort;
            setSort(field, state.sort === field ? !state.descending : field !== "name");
            if (state.entries.length) renderList();
        };
    }
    els.selectAll.onchange = () => els.selectAll.checked ? selectAll() : selectItems(new Set());
    els.selectRest.onclick = selectAll;
    document.getElementById("clear-selection").onclick = () => selectItems(new Set());
    document.getElementById("move-selected").onclick = () => chooseDestination(selectedEntries());
    document.getElementById("delete-selected").onclick = () => deleteEntries(selectedEntries());
    document.getElementById("move-cancel").onclick = () => els.picker.close();
    document.getElementById("cancel").onclick = () => els.edit.close("cancel");
    document.getElementById("viewer-close").onclick = () => els.viewer.close();
    const copyFolder = document.getElementById("copy-path");
    copyFolder.onclick = () => copyPath(copyFolder, state.volumeId + ":" + state.path);
    els.uploadButton.onclick = () => els.uploadInput.click();
    els.up.addEventListener("click", function () {
        if (state.route !== "volume") return;
        if (state.path === "/") window.location.hash = "";
        else navigate(state.volumeId, parentPath(state.path));
    });
    els.search.addEventListener("input", applySearch);
    els.search.addEventListener("keydown", event => {
        // Leaving the field closes the on-screen keyboard.
        if (event.key === "Enter" && !event.isComposing) els.search.blur();
    });
    els.refresh.addEventListener("click", function () {
        setStatus("");
        refresh();
    });
    els.homeRefresh.addEventListener("click", function () {
        setStatus("");
        refresh();
    });
    els.newFolder.addEventListener("click", newFolder);
    els.uploadInput.addEventListener("change", async function () {
        const files = Array.from(els.uploadInput.files || []);
        els.uploadInput.value = "";
        await handleUploads(() => pickedFiles(files));
    });
    // Cancel file drops even outside writable folders so the browser won't open the file.
    window.addEventListener("dragover", event => {
        if (!event.dataTransfer.types.includes("Files")) return;
        event.preventDefault();
        const allowed = canUpload();
        event.dataTransfer.dropEffect = allowed ? "copy" : "none";
        if (allowed && els.dropHint.hidden) {
            // Folders look like files until the drop, and some browsers hide the count.
            const count = event.dataTransfer.items.length;
            const what = count ? count + (count === 1 ? " item" : " items") : "files";
            els.dropLabel.textContent = "Drop to upload " + what + " to";
            els.dropFolder.textContent = state.path.split("/").filter(Boolean).pop()
                || volumeLabel(state.volumeId);
        }
        els.dropHint.hidden = !allowed;
    });
    window.addEventListener("dragleave", event => {
        if (!event.relatedTarget) els.dropHint.hidden = true;
    });
    window.addEventListener("drop", event => {
        els.dropHint.hidden = true;
        const transfer = event.dataTransfer;
        if (!transfer.types.includes("Files")) return;
        event.preventDefault();
        if (!canUpload()) return;
        // The browser clears the transfer when this handler returns, so take the entries now.
        const entries = Array.from(transfer.items, item => item.webkitGetAsEntry?.()).filter(Boolean);
        const files = Array.from(transfer.files);
        handleUploads(() => entries.length ? readDropped(entries) : pickedFiles(files));
    });
    if (typeof ResizeObserver === "function") {
        const observer = new ResizeObserver(fitPath);
        observer.observe(els.segments.closest(".path-row"));
        observer.observe(els.readOnly);
    }
    els.theme.addEventListener("click", () => {
        const dark = document.documentElement.classList.toggle("dark");
        try { localStorage.setItem("theme", dark ? "dark" : "light"); } catch { /* lasts until the page closes */ }
        showTheme();
    });
    matchMedia("(prefers-color-scheme: dark)").addEventListener?.("change", event => {
        try { if (localStorage.getItem("theme")) return; } catch { /* follow the system */ }
        document.documentElement.classList.toggle("dark", event.matches);
        showTheme();
    });
    showTheme();
    window.addEventListener("hashchange", () => {
        els.search.value = "";
        setStatus("");
        refresh();
    });
    refresh();
})();
