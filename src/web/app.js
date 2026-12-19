(function () {
    "use strict";

    const state = {
        path: "/",
        entries: [],
        canCreate: false,
        volumeId: "sd",
        sort: "name",
        descending: false,
        truncated: false,
        selected: new Set(),
    };

    const els = {
        volume: document.getElementById("volume"),
        volumeLabel: document.getElementById("volume-label"),
        used: document.getElementById("used"),
        meter: document.getElementById("meter"),
        count: document.getElementById("count"),
        readOnly: document.getElementById("read-only"),
        details: document.getElementById("details"),
        edit: document.getElementById("edit"),
        name: document.getElementById("name"),
        segments: document.getElementById("segments"),
        truncated: document.getElementById("truncated"),
        up: document.getElementById("up"),
        refresh: document.getElementById("refresh"),
        newFolder: document.getElementById("new-folder"),
        uploadInput: document.getElementById("upload-input"),
        uploadButton: document.getElementById("upload-button"),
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
        launch: document.getElementById("launch"),
        status: document.getElementById("status"),
        progress: document.getElementById("progress"),
        progressBar: document.getElementById("progress-bar"),
        progressLabel: document.getElementById("progress-label"),
    };

    let statusTimer;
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

    async function fetchJson(url, options) {
        const response = await fetch(url, options);
        const text = await response.text();
        let payload = null;
        if (text) {
            try {
                payload = JSON.parse(text);
            } catch (_) {
                payload = null;
            }
        }
        if (!response.ok) {
            const message = payload && payload.error && payload.error.message
                ? payload.error.message
                : "Request failed (" + response.status + ")";
            const error = new Error(message);
            error.status = response.status;
            error.code = payload && payload.error ? payload.error.code : "";
            throw error;
        }
        return payload;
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

    function renderPath() {
        els.up.hidden = state.path === "/";
        const root = document.querySelector("#path .root");
        root.removeAttribute("aria-current");
        document.getElementById("mount").textContent = state.volumeId + ":/";
        els.segments.replaceChildren();
        let path = "/";
        for (const part of state.path.split("/").filter(Boolean)) {
            path = joinPath(path, part);
            const crumb = element("a", "", part);
            crumb.href = "#" + encodePath(path);
            crumb.title = state.volumeId + ":" + path;
            els.segments.append(icon("next"), crumb);
        }
        const current = els.segments.lastElementChild || root;
        current.setAttribute("aria-current", "page");
        els.segments.scrollLeft = els.segments.scrollWidth;
    }

    function downloadLink(entry, withLabel) {
        const link = element("a", withLabel ? "button primary" : "quiet");
        link.href = "/api/download?path=" + encodePath(joinPath(state.path, entry.name));
        link.download = entry.name;
        link.title = "Download " + entry.name;
        link.setAttribute("aria-label", link.title);
        link.append(icon("download"));
        if (withLabel) link.append("Download");
        return link;
    }

    let viewerRequest = 0;
    async function openText(entry) {
        const request = ++viewerRequest;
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
        content.textContent = "";
        download.href = "/api/download?path=" + encodePath(path);
        download.title = "Download " + entry.name;
        els.viewer.showModal();
        try {
            const response = await fetch("/api/text?path=" + encodePath(path));
            const text = await response.text();
            if (request !== viewerRequest || !els.viewer.open) return;
            if (!response.ok) {
                let message = "Cannot read the file (" + response.status + ").";
                try {
                    const payload = JSON.parse(text);
                    if (payload && payload.error && payload.error.message) {
                        message = payload.error.message;
                    }
                } catch (_) {
                    // Keep the status-based message when the body is not JSON.
                }
                throw new Error(message);
            }
            const details = [state.volumeId + ":" + path];
            const sizeHeader = response.headers.get("X-File-Size");
            const fullSize = sizeHeader === null ? NaN : Number(sizeHeader);
            if (Number.isFinite(fullSize) && fullSize >= 0) {
                details.push(formatBytes(fullSize));
            }
            if (response.headers.get("X-Preview-Truncated") === "true") {
                details.push("Only the beginning is shown; download the file to read the rest.");
            }
            meta.textContent = details.join(" · ");
            content.textContent = text || "This file is empty.";
        } catch (error) {
            if (request !== viewerRequest || !els.viewer.open) return;
            meta.textContent = error.message;
            meta.classList.add("error");
        }
    }

    let launchSequence = 0;
    function confirmLaunch(entry) {
        if (!entry.canLaunch) return;
        const path = joinPath(state.path, entry.name);
        const sequence = ++launchSequence;
        els.details.close();
        document.getElementById("launch-title").replaceChildren(
            icon("nso"), element("span", "", entry.name)
        );
        document.getElementById("launch-detail").textContent =
            "This sends " + entry.name + " to CivSwitchNativeLoader on the console's port 6767. " +
            "The loader replaces sd:/main and starts the NSO under the donor title's NPDM.";
        const result = document.getElementById("launch-result");
        const progress = document.getElementById("launch-progress");
        const confirm = document.getElementById("launch-confirm");
        const cancel = document.getElementById("launch-cancel");
        result.textContent = "";
        result.classList.remove("error", "success");
        progress.hidden = true;
        confirm.hidden = false;
        confirm.disabled = false;
        cancel.disabled = false;
        cancel.textContent = "Cancel";
        confirm.onclick = async () => {
            confirm.disabled = true;
            cancel.disabled = true;
            progress.hidden = false;
            result.classList.remove("error", "success");
            result.textContent = "Sending " + entry.name + " to the loader…";
            try {
                const payload = await fetchJson(
                    "/api/launch?path=" + encodePath(path), { method: "POST" }
                );
                if (sequence !== launchSequence || !els.launch.open) return;
                result.textContent = "Launched " + entry.name + " (pid " + payload.pid + ").";
                result.classList.add("success");
                setStatus("Launched " + entry.name + " (pid " + payload.pid + ").");
            } catch (error) {
                if (sequence !== launchSequence || !els.launch.open) return;
                result.textContent = "Launch failed: " + error.message;
                result.classList.add("error");
            } finally {
                if (sequence === launchSequence && els.launch.open) {
                    progress.hidden = true;
                    confirm.hidden = true;
                    cancel.disabled = false;
                    cancel.textContent = "Close";
                }
            }
        };
        cancel.onclick = () => els.launch.close();
        els.launch.showModal();
    }

    function showDetails(entry) {
        const title = document.getElementById("entry-title");
        title.replaceChildren(icon(entryKind(entry)), element("span", "", entry.name));
        const properties = document.getElementById("properties");
        properties.replaceChildren();
        function property(label, value) {
            properties.append(element("dt", "", label), element("dd", "", value));
        }
        property("Location", state.volumeId + ":" + state.path);
        property("Type", entry.type === "dir" ? "Folder" : "File");
        if (entry.type === "file") property("Size", entry.size.toLocaleString("en") + " bytes");
        property("Modified", formatTime(entry.modified, true));
        property("Created", formatTime(entry.created, true));
        property("Accessed", formatTime(entry.accessed, true));
        property("Access", entry.canWrite ? "Read and write" : "Read-only");

        const actions = document.getElementById("entry-actions");
        actions.replaceChildren();
        if (entry.canWrite) {
            const remove = element("button", "danger", "Delete");
            const rename = element("button", "", "Rename");
            const move = element("button", "", "Move");
            remove.onclick = () => deleteEntries([entry]);
            rename.onclick = () => renameEntry(entry);
            move.onclick = () => chooseDestination([entry]);
            actions.append(remove, rename, move);
        }
        if (entry.canLaunch) {
            const launch = element("button", "primary", "Launch");
            launch.onclick = () => confirmLaunch(entry);
            actions.append(launch);
        }
        if (entry.canView) {
            const view = element("button", "", "View");
            view.onclick = () => openText(entry);
            actions.append(view);
        }
        if (entry.canDownload) actions.append(downloadLink(entry, true));
        els.details.showModal();
    }

    let lastChecked = null;

    function selectedEntries() {
        return state.entries.filter(entry => entry.canWrite && state.selected.has(entry.name));
    }

    function updateSelection() {
        const count = state.selected.size;
        const available = state.entries.filter(entry => entry.canWrite).length;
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
        selectItems(new Set(state.entries.filter(entry => entry.canWrite).map(entry => entry.name)));
    }

    function selectionBox(entry) {
        const label = element("label", "check");
        const box = element("input");
        box.type = "checkbox";
        box.value = entry.name;
        box.setAttribute("aria-label", "Select " + entry.name);
        box.disabled = !entry.canWrite;
        box.checked = state.selected.has(entry.name);
        label.title = entry.canWrite ? "Select " + entry.name : "Read-only";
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
        name.append(icon(entryKind(entry)), element("span", "filename", entry.name));
        name.onclick = entry.type === "dir"
            ? () => navigate(joinPath(state.path, entry.name))
            : entry.canView
                ? () => openText(entry)
                : entry.canLaunch
                    ? () => confirmLaunch(entry)
                    : () => showDetails(entry);
        if (!entry.canWrite) {
            const lock = element("span", "badge");
            lock.title = "Read-only";
            lock.append(icon("lock"), element("span", "", "Read-only"));
            name.append(lock);
        }
        const cell = element("div", "name-cell");
        cell.append(selectionBox(entry), name);
        main.append(cell);
        row.append(main, element("td", "size", entry.type === "dir" ? "Folder" : formatBytes(entry.size)));
        for (const field of ["modified", "created"]) {
            const cell = element("td", field, formatTime(entry[field]));
            cell.title = formatTime(entry[field], true);
            row.append(cell);
        }
        const actions = element("td", "actions");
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
        const entries = [...state.entries].sort(compareEntries);
        const folders = entries.filter(entry => entry.type === "dir").length;
        const files = entries.length - folders;
        els.count.textContent = `${folders} folder${folders === 1 ? "" : "s"} · ${files} file${files === 1 ? "" : "s"}`;
        els.truncated.hidden = !state.truncated;
        lastChecked = null;
        els.list.replaceChildren(...entries.map(entryRow));
        updateSelection();
        if (!entries.length) {
            const row = element("tr");
            const cell = element("td", "empty", "This folder is empty.");
            cell.colSpan = 5;
            row.append(cell);
            els.list.append(row);
        }
    }

    function showProgress(visible, label, fraction) {
        els.progress.hidden = !visible;
        if (!visible) {
            return;
        }
        els.progressLabel.textContent = label;
        els.progressBar.value = Math.max(0, Math.min(100, Math.round(fraction * 100)));
    }

    function uploadWithProgress(file, destPath, overwrite, onProgress) {
        return new Promise(function (resolve, reject) {
            const request = new XMLHttpRequest();
            const url = "/api/upload?path=" + encodePath(destPath) +
                "&overwrite=" + (overwrite ? "1" : "0");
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

    async function uploadOneWithRetry(file, destPath, overwrite, index, total) {
        let allowOverwrite = overwrite;
        for (let attempt = 0; attempt < 2; attempt += 1) {
            try {
                await uploadWithProgress(file, destPath, allowOverwrite, function (loaded, loadedTotal) {
                    const prefix = total > 1 ? "(" + (index + 1) + "/" + total + ") " : "";
                    showProgress(
                        true,
                        prefix + file.name + ": " + formatBytes(loaded) + " / " + formatBytes(loadedTotal),
                        loadedTotal ? loaded / loadedTotal : 0
                    );
                });
                setStatus("Uploaded " + file.name + ".");
                return;
            } catch (error) {
                if (!allowOverwrite && error.status === 409 && error.code === "exists" && attempt === 0) {
                    if (window.confirm('"' + file.name + '" already exists. Replace it?')) {
                        allowOverwrite = true;
                        continue;
                    }
                    setStatus("Skipped " + file.name + ".");
                    return;
                }
                setStatus('Upload "' + file.name + '" failed: ' + error.message, true);
                return;
            }
        }
    }

    async function handleUploads(files) {
        const destination = state.path;
        const known = new Map(state.entries.map(function (entry) {
            return [entry.name, entry];
        }));
        for (let index = 0; index < files.length; index += 1) {
            const file = files[index];
            const destPath = joinPath(destination, file.name);
            let overwrite = false;
            const existing = known.get(file.name);
            if (existing) {
                if (existing.type !== "file") {
                    setStatus('Cannot replace folder "' + file.name + '".', true);
                    continue;
                }
                if (!window.confirm('Replace "' + file.name + '" on the SD card?')) {
                    continue;
                }
                overwrite = true;
            }
            await uploadOneWithRetry(file, destPath, overwrite, index, files.length);
        }
        showProgress(false);
        await refresh();
    }

    let listingRequest = 0;
    async function loadPath(path) {
        const request = ++listingRequest;
        els.details.close();
        els.edit.close();
        els.picker.close();
        state.path = path;
        state.entries = [];
        state.selected.clear();
        updateSelection();
        state.canCreate = false;
        els.newFolder.disabled = els.uploadButton.disabled = true;
        els.readOnly.hidden = true;
        els.truncated.hidden = true;
        els.list.replaceChildren();
        els.count.textContent = "Loading…";
        renderPath();
        try {
            const listing = await fetchJson("/api/list?path=" + encodePath(path));
            if (request !== listingRequest) return;
            state.path = listing.path;
            state.volumeId = listing.volumeId;
            state.entries = listing.entries;
            state.truncated = listing.truncated;
            state.canCreate = listing.canCreate;
            els.newFolder.disabled = els.uploadButton.disabled = !state.canCreate;
            els.readOnly.hidden = state.canCreate;
            renderPath();
            renderList();
        } catch (error) {
            if (request !== listingRequest) return;
            els.count.textContent = "";
            setStatus(error.message, true);
        }
    }

    function navigate(path) {
        if (path === state.path) {
            loadPath(path);
            return;
        }
        const target = "#" + encodePath(path);
        if (window.location.hash === target) {
            loadPath(path);
        } else {
            window.location.hash = target;
        }
    }

    function pathFromHash() {
        const raw = window.location.hash.replace(/^#/, "");
        if (!raw) {
            return "/";
        }
        try {
            return decodeURIComponent(raw);
        } catch (_) {
            return "/";
        }
    }

    async function loadVolumes() {
        let volume;
        try {
            const data = await fetchJson("/api/volumes");
            volume = data.volumes.find(item => item.id === state.volumeId);
        } catch (error) {
            setStatus(error.message, true);
        }
        els.meter.hidden = true;
        if (volume) {
            els.volumeLabel.textContent = volume.label;
            document.getElementById("root-label").textContent = volume.label;
        }
        if (volume?.state === "ready") {
            els.volume.textContent = formatBytes(volume.freeBytes) + " free of " + formatBytes(volume.totalBytes);
            if (volume.totalBytes > 0) {
                const percent = 100 * (1 - volume.freeBytes / volume.totalBytes);
                els.used.style.width = Math.min(100, Math.max(0, percent)) + "%";
                els.meter.title = percent.toFixed(1) + "% used";
                els.meter.hidden = false;
            }
        } else if (volume?.state === "capacity_unavailable") {
            els.volume.textContent = "Capacity unavailable";
        } else {
            els.volume.textContent = volume?.inserted === false ? "No card inserted" : "Unavailable";
        }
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
        const folder = state.path;
        const name = await ask("New folder", "Create");
        if (!name) {
            return;
        }
        const target = joinPath(folder, name);
        try {
            await fetchJson("/api/folder?path=" + encodePath(target), { method: "POST" });
            setStatus("Created " + name + ".");
            await refresh();
        } catch (error) {
            setStatus(error.message, true);
        }
    }

    async function renameEntry(entry) {
        const source = joinPath(state.path, entry.name);
        const name = await ask("Rename", "Rename", entry.name);
        if (!name || name === entry.name) {
            return;
        }
        try {
            await fetchJson(
                "/api/rename?path=" + encodePath(source) + "&name=" + encodePath(name),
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
        const source = state.path;
        const warning = entries.some(entry => entry.type === "dir")
            ? "This will also delete everything inside the selected folders. This cannot be undone."
            : "This cannot be undone.";
        if (await ask("Delete " + itemCount(entries) + " permanently?", "Delete", "", warning, entries)) {
            await runBatch(source, entries, null);
        }
    }

    let pickerRequest = 0;
    function chooseDestination(entries) {
        const source = state.path;
        els.details.close();
        document.getElementById("move-title").textContent = entries.length === 1
            ? `Move “${entries[0].name}”` : "Move " + itemCount(entries);
        els.picker.showModal();

        async function browse(path) {
            const request = ++pickerRequest;
            const atSource = path === source;
            const location = document.getElementById("move-path");
            location.textContent = state.volumeId + ":" + path;
            location.scrollTop = location.scrollHeight;
            els.moveUp.disabled = path === "/";
            els.moveUp.onclick = () => browse(parentPath(path));
            els.moveHere.disabled = true;
            els.moveNote.textContent = "";
            els.folders.replaceChildren(element("p", "", "Loading…"));
            try {
                const listing = await fetchJson("/api/list?path=" + encodePath(path));
                if (!els.picker.open || request !== pickerRequest) return;
                const folders = listing.entries.filter(entry => entry.type === "dir");
                els.folders.replaceChildren();
                for (const folder of folders) {
                    const button = element("button");
                    const moving = atSource && entries.some(entry => entry.name === folder.name);
                    button.disabled = moving || !folder.canWrite;
                    button.append(icon("dir"), element("span", "", folder.name), icon(button.disabled ? "lock" : "next"));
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
                    runBatch(source, entries, path);
                };
            } catch (error) {
                if (request === pickerRequest) els.folders.replaceChildren(element("p", "", error.message));
            }
        }
        browse(source);
    }

    // Snapshot the source before opening a dialog: even browser history changes
    // must not redirect a pending request to a different file of the same name.
    async function runBatch(source, entries, destination) {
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
            const path = encodePath(joinPath(source, entry.name));
            try {
                if (moving) {
                    await fetchJson(`/api/move?path=${path}&destination=${encodePath(destination)}`, { method: "POST" });
                } else {
                    await fetchJson("/api/file?path=" + path, { method: "DELETE" });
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
            if (state.path === source) {
                const remaining = state.entries.filter(entry => entry.canWrite && failed.has(entry.name));
                selectItems(new Set(remaining.map(entry => entry.name)));
            }
            title.textContent = `${summary} · ${failed.size} failed`;
            progress.hidden = true;
            done.hidden = false;
            done.querySelector("button").focus();
        } else {
            els.batch.close();
            setStatus(summary + (moving ? ` to ${state.volumeId}:${destination}` : "") + ".");
        }
    }

    async function refresh() {
        await Promise.allSettled([loadVolumes(), loadPath(state.path)]);
    }

    for (const button of document.querySelectorAll("[data-sort]")) {
        button.onclick = () => {
            const field = button.dataset.sort;
            state.descending = state.sort === field ? !state.descending : field !== "name";
            state.sort = field;
            document.querySelector("[aria-sort]").removeAttribute("aria-sort");
            button.parentElement.setAttribute("aria-sort", state.descending ? "descending" : "ascending");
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
    els.viewer.addEventListener("close", () => {
        viewerRequest += 1;
    });
    els.launch.addEventListener("close", () => {
        launchSequence += 1;
    });
    els.uploadButton.onclick = () => els.uploadInput.click();
    els.up.addEventListener("click", function () {
        navigate(parentPath(state.path));
    });
    els.refresh.addEventListener("click", function () {
        setStatus("");
        refresh();
    });
    els.newFolder.addEventListener("click", newFolder);
    els.uploadInput.addEventListener("change", async function () {
        const files = Array.from(els.uploadInput.files || []);
        els.uploadInput.value = "";
        if (!files.length) {
            return;
        }
        if (!state.canCreate) {
            setStatus("This folder is read-only.", true);
            return;
        }
        await handleUploads(files);
    });
    els.segments.addEventListener("scroll", () => {
        els.segments.classList.toggle("scrolled", els.segments.scrollLeft > 0);
    });
    new ResizeObserver(() => {
        els.segments.scrollLeft = els.segments.scrollWidth;
    }).observe(els.segments);
    window.addEventListener("hashchange", function () {
        setStatus("");
        loadPath(pathFromHash());
    });

    (async function start() {
        state.path = pathFromHash();
        await refresh();
    })();
})();
