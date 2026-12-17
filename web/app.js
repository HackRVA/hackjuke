(function () {
  "use strict";

  var state = {
    status: null,
    current: null,
    queue: [],
    lastPlaylistVer: -1,
    browsePath: "",
    searchQuery: "",
    rightTab: "browse",
    activePlaylist: "",
    playlists: [],
    isSeeking: false,
    isAdjustingVol: false,
    lastStatusFetchMs: 0,
    baseElapsed: 0,
    canControl: true
  };

  var THEME_STORAGE_KEY = "hackjuke_theme";
  var THEME_PRESETS = {
    amber: { bg: "#120d05", panel: "#1c1509", text: "#ffdf9e", accent: "#ffb000", danger: "#ff5533" },
    cyan: { bg: "#071018", panel: "#0f1c28", text: "#d8f3ff", accent: "#00d8ff", danger: "#ff5c7a" },
    synthwave: { bg: "#140c24", panel: "#201336", text: "#f4e8ff", accent: "#ff4fd8", danger: "#ff4b6e" },
    light: { bg: "#f4f6f8", panel: "#ffffff", text: "#1b1f24", accent: "#0f7b3e", danger: "#cf222e" }
  };
  var THEME_VARS = [
    "--bg", "--panel", "--panel-alt", "--border", "--border-hover",
    "--text", "--muted", "--accent", "--accent-dim", "--accent-border",
    "--accent-fg", "--danger", "--danger-dim", "--danger-border",
    "--btn-bg", "--btn-hover"
  ];

  var el = {
    badge: document.getElementById("mpd-badge"),
    badgeText: document.getElementById("mpd-badge-text"),
    spectatorBadge: document.getElementById("spectator-badge"),
    btnTheme: document.getElementById("btn-theme"),
    themePanel: document.getElementById("theme-panel"),
    themeSelect: document.getElementById("theme-select"),
    themeBg: document.getElementById("theme-bg"),
    themePanelColor: document.getElementById("theme-panel-color"),
    themeText: document.getElementById("theme-text"),
    themeAccent: document.getElementById("theme-accent"),
    themeDanger: document.getElementById("theme-danger"),
    btnThemeReset: document.getElementById("btn-theme-reset"),
    btnThemeClose: document.getElementById("btn-theme-close"),
    btnRescan: document.getElementById("btn-rescan"),
    npTitle: document.getElementById("np-title"),
    npSub: document.getElementById("np-sub"),
    npState: document.getElementById("np-state"),
    timeElapsed: document.getElementById("time-elapsed"),
    timeDuration: document.getElementById("time-duration"),
    seekBar: document.getElementById("seek-bar"),
    btnPrev: document.getElementById("btn-prev"),
    btnPlayPause: document.getElementById("btn-playpause"),
    btnStop: document.getElementById("btn-stop"),
    btnNext: document.getElementById("btn-next"),
    volSlider: document.getElementById("vol-slider"),
    volValue: document.getElementById("vol-value"),
    modeButtons: document.querySelectorAll(".btn-mode"),
    queueCount: document.getElementById("queue-count"),
    queueList: document.getElementById("queue-list"),
    btnSavePlaylist: document.getElementById("btn-save-playlist"),
    btnShuffle: document.getElementById("btn-shuffle"),
    btnClear: document.getElementById("btn-clear"),
    tabBrowse: document.getElementById("tab-browse"),
    tabPlaylists: document.getElementById("tab-playlists"),
    searchWrap: document.getElementById("search-wrap"),
    searchInput: document.getElementById("search-input"),
    btnSearchClear: document.getElementById("btn-search-clear"),
    breadcrumbs: document.getElementById("breadcrumbs"),
    libraryList: document.getElementById("library-list"),
    toastContainer: document.getElementById("toast-container")
  };

  function toast(msg, isError) {
    var div = document.createElement("div");
    div.className = "toast" + (isError ? " error" : "");
    div.textContent = msg;
    el.toastContainer.appendChild(div);
    setTimeout(function () {
      if (div.parentNode) div.parentNode.removeChild(div);
    }, 3200);
  }

  function basename(path) {
    if (!path) return "";
    var idx = path.lastIndexOf("/");
    return idx >= 0 ? path.slice(idx + 1) : path;
  }

  function songLabel(song) {
    if (!song) return "Nothing Playing";
    return song.title || basename(song.file) || "Unknown Track";
  }

  function songSub(song) {
    if (!song) return "";
    var parts = [];
    if (song.artist) parts.push(song.artist);
    if (song.album) parts.push(song.album);
    if (parts.length === 0 && song.file) parts.push(song.file);
    return parts.join(" — ");
  }

  function buildSongSub(song) {
    var sub = document.createElement("div");
    sub.className = "row-sub row-sub-meta";
    var hasDur = song && song.duration > 0;
    var subText = songSub(song);

    if (hasDur) {
      var dur = document.createElement("span");
      dur.className = "row-dur";
      dur.textContent = fmtTime(song.duration);
      sub.appendChild(dur);
    }

    if (subText) {
      var text = document.createElement("span");
      text.className = "row-sub-text";
      text.textContent = hasDur ? ("\u00B7 " + subText) : subText;
      sub.appendChild(text);
    }

    return sub;
  }

  function fmtTime(sec) {
    if (!isFinite(sec) || sec < 0) sec = 0;
    var whole = Math.floor(sec);
    var mins = Math.floor(whole / 60);
    var secs = whole % 60;
    return mins + ":" + (secs < 10 ? "0" + secs : String(secs));
  }

  async function apiGet(url) {
    var resp = await fetch(url, { cache: "no-store" });
    var data = await resp.json();
    if (!resp.ok || !data.ok) {
      throw new Error(data.error || ("HTTP " + resp.status));
    }
    return data;
  }

  async function apiPost(url, params) {
    var body = new URLSearchParams(params || {});
    var resp = await fetch(url, {
      method: "POST",
      headers: {
        "Content-Type": "application/x-www-form-urlencoded",
        "X-Requested-With": "hackjuke"
      },
      body: body.toString()
    });
    var data = await resp.json();
    if (!resp.ok || !data.ok) {
      throw new Error(data.error || ("HTTP " + resp.status));
    }
    return data;
  }

  function renderStatus() {
    var st = state.status;
    var cur = state.current;
    if (!st) return;

    el.badge.className = "badge badge-online";
    el.badgeText.textContent = st.updating_db ? "MPD Connected (Scanning)" : "MPD Connected";

    el.npState.textContent = (st.state || "stop").toUpperCase();
    if (cur) {
      el.npTitle.textContent = songLabel(cur);
      el.npSub.textContent = songSub(cur) || "Unknown Artist";
    } else {
      el.npTitle.textContent = "Nothing Playing";
      el.npSub.textContent = "Add tracks from the library to get started";
    }

    el.btnPlayPause.textContent = st.state === "play" ? "\u23F8 Pause" : "\u25B6 Play";

    if (!state.isAdjustingVol) {
      if (st.volume < 0) {
        el.volSlider.disabled = true;
        el.volValue.textContent = "N/A";
      } else {
        el.volSlider.disabled = false;
        el.volSlider.value = String(st.volume);
        el.volValue.textContent = st.volume + "%";
      }
    }

    el.modeButtons.forEach(function (btn) {
      var mode = btn.getAttribute("data-mode");
      var active = Boolean(st[mode]);
      btn.classList.toggle("active", active);
    });

    var dur = st.duration > 0 ? st.duration : (cur && cur.duration > 0 ? cur.duration : 0);
    if (!state.isSeeking) {
      el.seekBar.max = String(dur > 0 ? dur : 100);
      el.seekBar.disabled = !state.canControl || dur <= 0 || st.state === "stop";
      el.timeDuration.textContent = fmtTime(dur);
    }

    updateProgressDisplay();
  }

  function updateProgressDisplay() {
    var st = state.status;
    if (!st || state.isSeeking) return;
    var elapsed = state.baseElapsed;
    if (st.state === "play" && state.lastStatusFetchMs > 0) {
      elapsed += (Date.now() - state.lastStatusFetchMs) / 1000;
    }
    var dur = st.duration > 0 ? st.duration : (state.current ? state.current.duration : 0);
    if (dur > 0 && elapsed > dur) elapsed = dur;
    if (elapsed < 0) elapsed = 0;
    el.timeElapsed.textContent = fmtTime(elapsed);
    if (dur > 0) {
      el.seekBar.value = String(elapsed);
    } else {
      el.seekBar.value = "0";
    }
  }

  function renderQueue() {
    el.queueCount.textContent = String(state.queue.length);
    el.queueList.textContent = "";

    if (state.queue.length === 0) {
      var empty = document.createElement("div");
      empty.className = "empty-msg";
      empty.textContent = "Queue is empty.";
      el.queueList.appendChild(empty);
      return;
    }

    var currentId = state.status ? state.status.songid : -1;
    state.queue.forEach(function (song, idx) {
      var row = document.createElement("div");
      row.className = "list-row" + (song.id === currentId ? " active" : "");

      var main = document.createElement("div");
      main.className = "row-main queue-row-main";
      main.addEventListener("click", function () {
        if (!state.canControl) return;
        runAction(function () { return apiPost("/api/play", { id: song.id }); });
      });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = (idx + 1) + ". " + songLabel(song);

      var sub = buildSongSub(song);

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions row-actions-queue queue-edit-actions";

      var upBtn = document.createElement("button");
      upBtn.className = "btn btn-sm";
      upBtn.type = "button";
      upBtn.textContent = "\u2191";
      upBtn.title = "Move up";
      upBtn.disabled = idx === 0;
      upBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/move", { id: song.id, to: idx - 1 });
        }, true);
      });

      var downBtn = document.createElement("button");
      downBtn.className = "btn btn-sm";
      downBtn.type = "button";
      downBtn.textContent = "\u2193";
      downBtn.title = "Move down";
      downBtn.disabled = idx === state.queue.length - 1;
      downBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/move", { id: song.id, to: idx + 1 });
        }, true);
      });

      var delBtn = document.createElement("button");
      delBtn.className = "btn btn-danger btn-sm";
      delBtn.type = "button";
      delBtn.textContent = "\u2715";
      delBtn.title = "Remove from queue";
      delBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/delete", { id: song.id });
        }, true);
      });

      actions.appendChild(upBtn);
      actions.appendChild(downBtn);
      actions.appendChild(delBtn);

      row.appendChild(actions);
      row.appendChild(main);
      el.queueList.appendChild(row);
    });
  }

  function renderBreadcrumbs() {
    el.breadcrumbs.textContent = "";
    if (state.rightTab === "playlists") {
      if (!state.activePlaylist) {
        var plLabel = document.createElement("span");
        plLabel.textContent = "Stored Playlists";
        el.breadcrumbs.appendChild(plLabel);
        return;
      }
      var backBtn = document.createElement("button");
      backBtn.className = "crumb-btn";
      backBtn.type = "button";
      backBtn.textContent = "Playlists";
      backBtn.addEventListener("click", function () { loadPlaylists(); });
      el.breadcrumbs.appendChild(backBtn);

      var sepPl = document.createElement("span");
      sepPl.textContent = "/";
      el.breadcrumbs.appendChild(sepPl);

      var nameSpan = document.createElement("span");
      nameSpan.textContent = state.activePlaylist;
      el.breadcrumbs.appendChild(nameSpan);

      var plActions = document.createElement("span");
      plActions.className = "crumb-actions lib-add-actions";

      var qAllBtn = document.createElement("button");
      qAllBtn.className = "btn btn-sm";
      qAllBtn.type = "button";
      qAllBtn.textContent = "+ Queue All";
      qAllBtn.addEventListener("click", function () {
        var name = state.activePlaylist;
        runAction(function () {
          return apiPost("/api/playlists/load", { name: name });
        }, true).then(function (ok) {
          if (ok) toast("Queued playlist: " + name);
        });
      });

      var playAllBtn = document.createElement("button");
      playAllBtn.className = "btn btn-primary btn-sm";
      playAllBtn.type = "button";
      playAllBtn.textContent = "Play All";
      playAllBtn.addEventListener("click", function () {
        var name = state.activePlaylist;
        if (!window.confirm('Replace current queue and play "' + name + '"?')) return;
        runAction(function () {
          return apiPost("/api/playlists/load", { name: name, replace: "1" });
        }, true).then(function (ok) {
          if (ok) toast("Playing playlist: " + name);
        });
      });

      plActions.appendChild(qAllBtn);
      plActions.appendChild(playAllBtn);
      el.breadcrumbs.appendChild(plActions);
      return;
    }

    if (state.searchQuery) {
      var label = document.createElement("span");
      label.textContent = 'Search results for "' + state.searchQuery + '"';
      el.breadcrumbs.appendChild(label);
      return;
    }

    var rootBtn = document.createElement("button");
    rootBtn.className = "crumb-btn";
    rootBtn.type = "button";
    rootBtn.textContent = "Library";
    rootBtn.addEventListener("click", function () { loadBrowse(""); });
    el.breadcrumbs.appendChild(rootBtn);

    if (!state.browsePath) return;
    var parts = state.browsePath.split("/");
    var accum = "";
    parts.forEach(function (part) {
      if (!part) return;
      accum = accum ? (accum + "/" + part) : part;
      var sep = document.createElement("span");
      sep.textContent = "/";
      el.breadcrumbs.appendChild(sep);

      var btn = document.createElement("button");
      btn.className = "crumb-btn";
      btn.type = "button";
      btn.textContent = part;
      (function (targetPath) {
        btn.addEventListener("click", function () { loadBrowse(targetPath); });
      })(accum);
      el.breadcrumbs.appendChild(btn);
    });
  }

  function renderLibrary(dirs, files) {
    renderBreadcrumbs();
    el.libraryList.textContent = "";

    if ((!dirs || dirs.length === 0) && (!files || files.length === 0)) {
      var empty = document.createElement("div");
      empty.className = "empty-msg";
      empty.textContent = state.searchQuery ? "No matching albums or tracks found." : "Directory is empty.";
      el.libraryList.appendChild(empty);
      return;
    }

    if (state.searchQuery && dirs && dirs.length > 0) {
      var dirHdr = document.createElement("div");
      dirHdr.className = "list-section-header";
      dirHdr.textContent = "Albums / Folders (" + dirs.length + ")";
      el.libraryList.appendChild(dirHdr);
    }

    (dirs || []).forEach(function (dirPath) {
      var row = document.createElement("div");
      row.className = "list-row";

      var main = document.createElement("div");
      main.className = "row-main";
      main.addEventListener("click", function () { loadBrowse(dirPath); });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = "\uD83D\uDCC1 " + basename(dirPath);

      var sub = document.createElement("div");
      sub.className = "row-sub";
      sub.textContent = dirPath;

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions row-actions-lib lib-add-actions";

      var addDirBtn = document.createElement("button");
      addDirBtn.className = "btn btn-sm";
      addDirBtn.type = "button";
      addDirBtn.textContent = "+ Add Folder";
      addDirBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/add", { uri: dirPath });
        }, true).then(function (ok) {
          if (ok) toast("Added folder: " + basename(dirPath));
        });
      });

      actions.appendChild(addDirBtn);
      row.appendChild(actions);
      row.appendChild(main);
      el.libraryList.appendChild(row);
    });

    if (state.searchQuery && files && files.length > 0) {
      var fileHdr = document.createElement("div");
      fileHdr.className = "list-section-header";
      fileHdr.textContent = "Tracks (" + files.length + ")";
      el.libraryList.appendChild(fileHdr);
    }

    (files || []).forEach(function (song) {
      var row = document.createElement("div");
      row.className = "list-row";

      var main = document.createElement("div");
      main.className = "row-main lib-file-main";
      main.addEventListener("click", function () {
        if (!state.canControl) return;
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file });
        }, true).then(function (ok) {
          if (ok) toast("Queued: " + songLabel(song));
        });
      });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = songLabel(song);

      var sub = buildSongSub(song);

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions row-actions-lib lib-add-actions";

      var addBtn = document.createElement("button");
      addBtn.className = "btn btn-sm";
      addBtn.type = "button";
      addBtn.textContent = "+ Queue";
      addBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file });
        }, true).then(function (ok) {
          if (ok) toast("Queued: " + songLabel(song));
        });
      });

      var playBtn = document.createElement("button");
      playBtn.className = "btn btn-primary btn-sm";
      playBtn.type = "button";
      playBtn.textContent = "Play";
      playBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file, play: "1" });
        }, true);
      });

      actions.appendChild(addBtn);
      actions.appendChild(playBtn);

      row.appendChild(actions);
      row.appendChild(main);
      el.libraryList.appendChild(row);
    });
  }

  function renderPlaylists(playlists) {
    renderBreadcrumbs();
    el.libraryList.textContent = "";

    if (!playlists || playlists.length === 0) {
      var empty = document.createElement("div");
      empty.className = "empty-msg";
      empty.textContent = "No saved playlists yet. Use Save on the Queue to create one.";
      el.libraryList.appendChild(empty);
      return;
    }

    playlists.forEach(function (pl) {
      var row = document.createElement("div");
      row.className = "list-row";

      var main = document.createElement("div");
      main.className = "row-main";
      main.addEventListener("click", function () { loadPlaylistTracks(pl.name); });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = pl.name;

      var sub = document.createElement("div");
      sub.className = "row-sub";
      sub.textContent = pl.last_modified ? ("Updated: " + pl.last_modified) : "Saved playlist";

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions row-actions-pl lib-add-actions";

      var addBtn = document.createElement("button");
      addBtn.className = "btn btn-sm";
      addBtn.type = "button";
      addBtn.textContent = "+ Queue";
      addBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/playlists/load", { name: pl.name });
        }, true).then(function (ok) {
          if (ok) toast("Queued playlist: " + pl.name);
        });
      });

      var playBtn = document.createElement("button");
      playBtn.className = "btn btn-primary btn-sm";
      playBtn.type = "button";
      playBtn.textContent = "Play";
      playBtn.addEventListener("click", function () {
        if (!window.confirm('Replace current queue and play "' + pl.name + '"?')) return;
        runAction(function () {
          return apiPost("/api/playlists/load", { name: pl.name, replace: "1" });
        }, true).then(function (ok) {
          if (ok) toast("Playing playlist: " + pl.name);
        });
      });

      var delBtn = document.createElement("button");
      delBtn.className = "btn btn-danger btn-sm";
      delBtn.type = "button";
      delBtn.textContent = "\u2715";
      delBtn.title = "Delete playlist";
      delBtn.addEventListener("click", function () {
        if (!window.confirm('Delete playlist "' + pl.name + '"?')) return;
        runAction(function () {
          return apiPost("/api/playlists/delete", { name: pl.name });
        }, false).then(function (ok) {
          if (ok) {
            toast("Deleted playlist: " + pl.name);
            loadPlaylists();
          }
        });
      });

      actions.appendChild(addBtn);
      actions.appendChild(playBtn);
      actions.appendChild(delBtn);

      row.appendChild(actions);
      row.appendChild(main);
      el.libraryList.appendChild(row);
    });
  }

  function renderPlaylistTracks(name, files) {
    renderBreadcrumbs();
    el.libraryList.textContent = "";

    if (!files || files.length === 0) {
      var empty = document.createElement("div");
      empty.className = "empty-msg";
      empty.textContent = "Playlist is empty.";
      el.libraryList.appendChild(empty);
      return;
    }

    files.forEach(function (song, idx) {
      var row = document.createElement("div");
      row.className = "list-row";

      var main = document.createElement("div");
      main.className = "row-main lib-file-main";
      main.addEventListener("click", function () {
        if (!state.canControl) return;
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file });
        }, true).then(function (ok) {
          if (ok) toast("Queued: " + songLabel(song));
        });
      });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = (idx + 1) + ". " + songLabel(song);

      var sub = buildSongSub(song);

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions row-actions-pl lib-add-actions";

      var addBtn = document.createElement("button");
      addBtn.className = "btn btn-sm";
      addBtn.type = "button";
      addBtn.textContent = "+ Queue";
      addBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file });
        }, true).then(function (ok) {
          if (ok) toast("Queued: " + songLabel(song));
        });
      });

      var playBtn = document.createElement("button");
      playBtn.className = "btn btn-primary btn-sm";
      playBtn.type = "button";
      playBtn.textContent = "Play";
      playBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file, play: "1" });
        }, true);
      });

      var delBtn = document.createElement("button");
      delBtn.className = "btn btn-danger btn-sm";
      delBtn.type = "button";
      delBtn.textContent = "\u2715";
      delBtn.title = "Remove from playlist";
      delBtn.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/playlists/delete_track", { name: name, pos: idx });
        }, false).then(function (ok) {
          if (ok) loadPlaylistTracks(name);
        });
      });

      actions.appendChild(addBtn);
      actions.appendChild(playBtn);
      actions.appendChild(delBtn);

      row.appendChild(actions);
      row.appendChild(main);
      el.libraryList.appendChild(row);
    });
  }

  async function fetchStatus(forceQueue) {
    try {
      var data = await apiGet("/api/status");
      var prevSongId = state.status ? state.status.songid : -1;
      state.canControl = data.can_control !== false;
      document.body.classList.toggle("spectator", !state.canControl);
      el.spectatorBadge.hidden = state.canControl;
      state.status = data.status;
      state.current = data.current;
      state.baseElapsed = data.status.elapsed || 0;
      state.lastStatusFetchMs = Date.now();
      renderStatus();

      if (forceQueue || data.status.playlist !== state.lastPlaylistVer) {
        state.lastPlaylistVer = data.status.playlist;
        await fetchQueue();
      } else if (data.status.songid !== prevSongId) {
        renderQueue();
      }
    } catch (err) {
      el.badge.className = "badge badge-offline";
      el.badgeText.textContent = "MPD Offline";
      el.npState.textContent = "OFFLINE";
    }
  }

  async function fetchQueue() {
    try {
      var data = await apiGet("/api/queue");
      state.queue = data.queue || [];
      renderQueue();
    } catch (err) {
      toast("Failed to load queue: " + err.message, true);
    }
  }

  async function loadBrowse(path) {
    state.searchQuery = "";
    el.searchInput.value = "";
    state.browsePath = path || "";
    try {
      var data = await apiGet("/api/browse?path=" + encodeURIComponent(state.browsePath));
      renderLibrary(data.directories, data.files);
    } catch (err) {
      toast("Browse failed: " + err.message, true);
    }
  }

  async function runSearch(query) {
    state.searchQuery = query;
    if (!query) {
      await loadBrowse(state.browsePath);
      return;
    }
    try {
      var data = await apiGet("/api/search?q=" + encodeURIComponent(query));
      if (state.searchQuery !== query || state.rightTab !== "browse") return;
      renderLibrary(data.directories || [], data.files || []);
    } catch (err) {
      toast("Search failed: " + err.message, true);
    }
  }

  async function loadPlaylists() {
    state.activePlaylist = "";
    try {
      var data = await apiGet("/api/playlists");
      state.playlists = data.playlists || [];
      if (state.rightTab === "playlists") {
        renderPlaylists(state.playlists);
      }
    } catch (err) {
      toast("Failed to load playlists: " + err.message, true);
    }
  }

  async function loadPlaylistTracks(name) {
    state.activePlaylist = name;
    try {
      var data = await apiGet("/api/playlists/tracks?name=" + encodeURIComponent(name));
      if (state.rightTab === "playlists" && state.activePlaylist === name) {
        renderPlaylistTracks(name, data.files);
      }
    } catch (err) {
      toast("Failed to load playlist: " + err.message, true);
    }
  }

  function setRightTab(tab) {
    state.rightTab = tab;
    var isPl = tab === "playlists";
    el.tabBrowse.classList.toggle("active", !isPl);
    el.tabPlaylists.classList.toggle("active", isPl);
    el.tabBrowse.setAttribute("aria-selected", isPl ? "false" : "true");
    el.tabPlaylists.setAttribute("aria-selected", isPl ? "true" : "false");
    el.searchWrap.hidden = isPl;
    if (isPl) {
      loadPlaylists();
    } else {
      loadBrowse(state.browsePath);
    }
  }

  async function runAction(fn, refreshQueue) {
    try {
      await fn();
      await fetchStatus(Boolean(refreshQueue));
      return true;
    } catch (err) {
      toast(err.message, true);
      return false;
    }
  }

  el.btnPrev.addEventListener("click", function () {
    runAction(function () { return apiPost("/api/prev"); });
  });

  el.btnPlayPause.addEventListener("click", function () {
    if (state.status && state.status.state === "play") {
      runAction(function () { return apiPost("/api/pause", { state: "1" }); });
    } else {
      runAction(function () { return apiPost("/api/play"); });
    }
  });

  el.btnStop.addEventListener("click", function () {
    runAction(function () { return apiPost("/api/stop"); });
  });

  el.btnNext.addEventListener("click", function () {
    runAction(function () { return apiPost("/api/next"); });
  });

  el.seekBar.addEventListener("input", function () {
    state.isSeeking = true;
    el.timeElapsed.textContent = fmtTime(Number(el.seekBar.value));
  });

  el.seekBar.addEventListener("change", function () {
    var sec = el.seekBar.value;
    state.isSeeking = false;
    runAction(function () { return apiPost("/api/seek", { time: sec }); });
  });

  el.volSlider.addEventListener("input", function () {
    state.isAdjustingVol = true;
    el.volValue.textContent = el.volSlider.value + "%";
  });

  el.volSlider.addEventListener("change", function () {
    var vol = el.volSlider.value;
    state.isAdjustingVol = false;
    runAction(function () { return apiPost("/api/volume", { vol: vol }); });
  });

  el.modeButtons.forEach(function (btn) {
    btn.addEventListener("click", function () {
      var mode = btn.getAttribute("data-mode");
      var nextState = state.status && state.status[mode] ? 0 : 1;
      runAction(function () { return apiPost("/api/mode", { mode: mode, state: nextState }); });
    });
  });

  el.btnSavePlaylist.addEventListener("click", async function () {
    var name = window.prompt("Save current queue as playlist:");
    if (!name) return;
    name = name.trim();
    if (!name) return;
    try {
      await apiPost("/api/playlists/save", { name: name });
      toast("Saved playlist: " + name);
      if (state.rightTab === "playlists") {
        loadPlaylists();
      }
    } catch (err) {
      if (/already exist/i.test(err.message)) {
        if (!window.confirm('Playlist "' + name + '" already exists. Overwrite it?')) return;
        try {
          await apiPost("/api/playlists/save", { name: name, overwrite: "1" });
          toast("Overwrote playlist: " + name);
          if (state.rightTab === "playlists") {
            loadPlaylists();
          }
        } catch (err2) {
          toast(err2.message, true);
        }
      } else {
        toast(err.message, true);
      }
    }
  });

  el.tabBrowse.addEventListener("click", function () {
    if (state.rightTab !== "browse") setRightTab("browse");
  });

  el.tabPlaylists.addEventListener("click", function () {
    if (state.rightTab !== "playlists") setRightTab("playlists");
  });

  el.btnShuffle.addEventListener("click", function () {
    runAction(function () { return apiPost("/api/queue/shuffle"); }, true).then(function (ok) {
      if (ok) toast("Queue shuffled");
    });
  });

  el.btnClear.addEventListener("click", function () {
    if (!window.confirm("Clear the entire playback queue?")) return;
    runAction(function () { return apiPost("/api/queue/clear"); }, true).then(function (ok) {
      if (ok) toast("Queue cleared");
    });
  });

  el.btnRescan.addEventListener("click", function () {
    runAction(function () { return apiPost("/api/update"); }).then(function (ok) {
      if (ok) toast("MPD library rescan started");
    });
  });

  var searchTimer = null;
  el.searchInput.addEventListener("input", function () {
    clearTimeout(searchTimer);
    var q = el.searchInput.value.trim();
    searchTimer = setTimeout(function () {
      runSearch(q);
    }, 250);
  });

  el.btnSearchClear.addEventListener("click", function () {
    clearTimeout(searchTimer);
    loadBrowse(state.browsePath);
  });

  function hexToRgb(hex) {
    var clean = String(hex || "").replace(/^#/, "");
    if (clean.length === 3) {
      clean = clean[0] + clean[0] + clean[1] + clean[1] + clean[2] + clean[2];
    }
    if (!/^[0-9a-fA-F]{6}$/.test(clean)) return { r: 0, g: 0, b: 0 };
    return {
      r: parseInt(clean.slice(0, 2), 16),
      g: parseInt(clean.slice(2, 4), 16),
      b: parseInt(clean.slice(4, 6), 16)
    };
  }

  function rgbToHex(r, g, b) {
    function clampHex(v) {
      var n = Math.max(0, Math.min(255, Math.round(v)));
      var s = n.toString(16);
      return s.length === 1 ? "0" + s : s;
    }
    return "#" + clampHex(r) + clampHex(g) + clampHex(b);
  }

  function normalizeToHex(val, fallback) {
    var s = String(val || "").trim();
    if (/^#[0-9a-fA-F]{3,6}$/.test(s)) {
      var rgb = hexToRgb(s);
      return rgbToHex(rgb.r, rgb.g, rgb.b);
    }
    var m = s.match(/^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)/i);
    if (m) {
      return rgbToHex(Number(m[1]), Number(m[2]), Number(m[3]));
    }
    return fallback;
  }

  function mixHex(hexA, hexB, weightB) {
    var a = hexToRgb(hexA);
    var b = hexToRgb(hexB);
    var w = Math.max(0, Math.min(1, weightB));
    return rgbToHex(
      a.r * (1 - w) + b.r * w,
      a.g * (1 - w) + b.g * w,
      a.b * (1 - w) + b.b * w
    );
  }

  function rgbaStr(hex, alpha) {
    var c = hexToRgb(hex);
    return "rgba(" + c.r + ", " + c.g + ", " + c.b + ", " + alpha + ")";
  }

  function contrastFg(hex) {
    var c = hexToRgb(hex);
    var lum = (0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b) / 255;
    return lum > 0.45 ? "#09110b" : "#ffffff";
  }

  function syncThemeInputs(colors) {
    el.themeBg.value = colors.bg;
    el.themePanelColor.value = colors.panel;
    el.themeText.value = colors.text;
    el.themeAccent.value = colors.accent;
    el.themeDanger.value = colors.danger;
  }

  function readComputedColors() {
    var cs = getComputedStyle(document.documentElement);
    return {
      bg: normalizeToHex(cs.getPropertyValue("--bg"), "#0d1117"),
      panel: normalizeToHex(cs.getPropertyValue("--panel"), "#161b22"),
      text: normalizeToHex(cs.getPropertyValue("--text"), "#e6edf3"),
      accent: normalizeToHex(cs.getPropertyValue("--accent"), "#39d353"),
      danger: normalizeToHex(cs.getPropertyValue("--danger"), "#f85149")
    };
  }

  function applyTheme(preset, customColors) {
    var rootStyle = document.documentElement.style;
    if (preset === "default") {
      THEME_VARS.forEach(function (v) { rootStyle.removeProperty(v); });
      el.themeSelect.value = "default";
      syncThemeInputs(readComputedColors());
      return;
    }

    var palette = THEME_PRESETS[preset] || customColors || readComputedColors();
    var derived = {
      "--bg": palette.bg,
      "--panel": palette.panel,
      "--panel-alt": mixHex(palette.panel, palette.text, 0.05),
      "--border": mixHex(palette.panel, palette.text, 0.14),
      "--border-hover": mixHex(palette.panel, palette.text, 0.28),
      "--text": palette.text,
      "--muted": mixHex(palette.text, palette.panel, 0.42),
      "--accent": palette.accent,
      "--accent-dim": rgbaStr(palette.accent, 0.16),
      "--accent-border": rgbaStr(palette.accent, 0.35),
      "--accent-fg": contrastFg(palette.accent),
      "--danger": palette.danger,
      "--danger-dim": rgbaStr(palette.danger, 0.2),
      "--danger-border": rgbaStr(palette.danger, 0.45),
      "--btn-bg": mixHex(palette.panel, palette.text, 0.07),
      "--btn-hover": mixHex(palette.panel, palette.text, 0.14)
    };

    Object.keys(derived).forEach(function (k) {
      rootStyle.setProperty(k, derived[k]);
    });
    el.themeSelect.value = THEME_PRESETS[preset] ? preset : "custom";
    syncThemeInputs(palette);
  }

  function saveTheme(preset, colors) {
    try {
      if (preset === "default") {
        window.localStorage.removeItem(THEME_STORAGE_KEY);
      } else {
        window.localStorage.setItem(THEME_STORAGE_KEY, JSON.stringify({
          preset: preset,
          colors: colors
        }));
      }
    } catch (e) {
      /* ignore storage errors */
    }
  }

  function loadSavedTheme() {
    try {
      var raw = window.localStorage.getItem(THEME_STORAGE_KEY);
      if (!raw) {
        applyTheme("default");
        return;
      }
      var parsed = JSON.parse(raw);
      if (parsed && parsed.preset) {
        applyTheme(parsed.preset, parsed.colors);
        return;
      }
    } catch (e) {
      /* ignore parse/storage errors */
    }
    applyTheme("default");
  }

  el.btnTheme.addEventListener("click", function () {
    var open = !el.themePanel.hidden;
    el.themePanel.hidden = open;
    el.btnTheme.setAttribute("aria-expanded", open ? "false" : "true");
  });

  el.btnThemeClose.addEventListener("click", function () {
    el.themePanel.hidden = true;
    el.btnTheme.setAttribute("aria-expanded", "false");
  });

  el.btnThemeReset.addEventListener("click", function () {
    applyTheme("default");
    saveTheme("default");
  });

  el.themeSelect.addEventListener("change", function () {
    var preset = el.themeSelect.value;
    if (preset === "default") {
      applyTheme("default");
      saveTheme("default");
    } else if (THEME_PRESETS[preset]) {
      applyTheme(preset);
      saveTheme(preset, THEME_PRESETS[preset]);
    } else {
      var custom = {
        bg: el.themeBg.value,
        panel: el.themePanelColor.value,
        text: el.themeText.value,
        accent: el.themeAccent.value,
        danger: el.themeDanger.value
      };
      applyTheme("custom", custom);
      saveTheme("custom", custom);
    }
  });

  [el.themeBg, el.themePanelColor, el.themeText, el.themeAccent, el.themeDanger].forEach(function (inp) {
    inp.addEventListener("input", function () {
      var custom = {
        bg: el.themeBg.value,
        panel: el.themePanelColor.value,
        text: el.themeText.value,
        accent: el.themeAccent.value,
        danger: el.themeDanger.value
      };
      applyTheme("custom", custom);
      saveTheme("custom", custom);
    });
  });

  loadSavedTheme();
  fetchStatus(true);
  loadBrowse("");
  setInterval(function () { fetchStatus(false); }, 1000);
  setInterval(updateProgressDisplay, 250);
})();
