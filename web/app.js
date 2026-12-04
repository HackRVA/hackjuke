(function () {
  "use strict";

  var state = {
    status: null,
    current: null,
    queue: [],
    lastPlaylistVer: -1,
    browsePath: "",
    searchQuery: "",
    isSeeking: false,
    isAdjustingVol: false,
    lastStatusFetchMs: 0,
    baseElapsed: 0
  };

  var el = {
    badge: document.getElementById("mpd-badge"),
    badgeText: document.getElementById("mpd-badge-text"),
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
    btnShuffle: document.getElementById("btn-shuffle"),
    btnClear: document.getElementById("btn-clear"),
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
      headers: { "Content-Type": "application/x-www-form-urlencoded" },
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
      el.seekBar.disabled = dur <= 0 || st.state === "stop";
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
      main.className = "row-main";
      main.addEventListener("click", function () {
        runAction(function () { return apiPost("/api/play", { id: song.id }); });
      });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = (idx + 1) + ". " + songLabel(song);

      var sub = document.createElement("div");
      sub.className = "row-sub";
      sub.textContent = songSub(song);

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions";

      if (song.duration > 0) {
        var dur = document.createElement("span");
        dur.className = "row-dur";
        dur.textContent = fmtTime(song.duration);
        actions.appendChild(dur);
      }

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

      row.appendChild(main);
      row.appendChild(actions);
      el.queueList.appendChild(row);
    });
  }

  function renderBreadcrumbs() {
    el.breadcrumbs.textContent = "";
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
      empty.textContent = state.searchQuery ? "No matching tracks found." : "Directory is empty.";
      el.libraryList.appendChild(empty);
      return;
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
      actions.className = "row-actions";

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
      row.appendChild(main);
      row.appendChild(actions);
      el.libraryList.appendChild(row);
    });

    (files || []).forEach(function (song) {
      var row = document.createElement("div");
      row.className = "list-row";

      var main = document.createElement("div");
      main.className = "row-main";
      main.addEventListener("click", function () {
        runAction(function () {
          return apiPost("/api/queue/add", { uri: song.file });
        }, true).then(function (ok) {
          if (ok) toast("Queued: " + songLabel(song));
        });
      });

      var title = document.createElement("div");
      title.className = "row-title";
      title.textContent = songLabel(song);

      var sub = document.createElement("div");
      sub.className = "row-sub";
      sub.textContent = songSub(song);

      main.appendChild(title);
      main.appendChild(sub);

      var actions = document.createElement("div");
      actions.className = "row-actions";

      if (song.duration > 0) {
        var dur = document.createElement("span");
        dur.className = "row-dur";
        dur.textContent = fmtTime(song.duration);
        actions.appendChild(dur);
      }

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

      row.appendChild(main);
      row.appendChild(actions);
      el.libraryList.appendChild(row);
    });
  }

  async function fetchStatus(forceQueue) {
    try {
      var data = await apiGet("/api/status");
      var prevSongId = state.status ? state.status.songid : -1;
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
      renderLibrary([], data.files);
    } catch (err) {
      toast("Search failed: " + err.message, true);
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

  fetchStatus(true);
  loadBrowse("");
  setInterval(function () { fetchStatus(false); }, 1000);
  setInterval(updateProgressDisplay, 250);
})();
