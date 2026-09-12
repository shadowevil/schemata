/* The single-page shell: routing, navigation, search UI, theme, table of
 * contents. No framework -- the whole site is a few hundred lines of DOM
 * work, and a dependency would have to be vendored to keep it offline.
 */
(function () {
  'use strict';

  var PAGES = window.SCHEMATA_DOCS || [];
  var BY_ID = {};
  PAGES.forEach(function (p) { BY_ID[p.id] = p; });

  var CATEGORY_ORDER = [
    'Start here', 'Modelling', 'Types and values',
    'Data access', 'Schema management', 'Reference'
  ];

  var el = {
    navTree: document.getElementById('navTree'),
    page: document.getElementById('page'),
    toc: document.getElementById('toc'),
    pager: document.getElementById('pager'),
    content: document.getElementById('content'),
    search: document.getElementById('search'),
    results: document.getElementById('searchResults'),
    sidebar: document.getElementById('sidebar'),
    backdrop: document.getElementById('backdrop'),
    navToggle: document.getElementById('navToggle'),
    themeToggle: document.getElementById('themeToggle')
  };

  // ------------------------------------------------------------------ theme

  var THEME_KEY = 'schemata-docs-theme';

  function applyTheme(mode) {
    document.documentElement.setAttribute('data-theme', mode);
    try { localStorage.setItem(THEME_KEY, mode); } catch (e) { /* private mode */ }
  }

  (function initTheme() {
    var saved = null;
    try { saved = localStorage.getItem(THEME_KEY); } catch (e) { /* ignore */ }
    document.documentElement.setAttribute('data-theme', saved || 'auto');
  })();

  el.themeToggle.addEventListener('click', function () {
    var now = document.documentElement.getAttribute('data-theme');
    var dark = now === 'dark' ||
      (now === 'auto' && window.matchMedia('(prefers-color-scheme: dark)').matches);
    applyTheme(dark ? 'light' : 'dark');
  });

  // ------------------------------------------------------------------- nav

  var NAV_KEY = 'schemata-docs-collapsed';

  function collapsedSet() {
    try { return new Set(JSON.parse(localStorage.getItem(NAV_KEY) || '[]')); }
    catch (e) { return new Set(); }
  }

  function saveCollapsed(set) {
    try { localStorage.setItem(NAV_KEY, JSON.stringify(Array.from(set))); }
    catch (e) { /* ignore */ }
  }

  function buildNav() {
    var collapsed = collapsedSet();
    var groups = {};
    PAGES.forEach(function (p) {
      (groups[p.category] = groups[p.category] || []).push(p);
    });

    var order = CATEGORY_ORDER.filter(function (c) { return groups[c]; });
    Object.keys(groups).forEach(function (c) {
      if (order.indexOf(c) < 0) order.push(c);
    });

    el.navTree.innerHTML = order.map(function (cat) {
      var isShut = collapsed.has(cat);
      var items = groups[cat].map(function (p) {
        return '<li><a href="#/' + p.id + '" data-page="' + p.id + '">' + p.title + '</a></li>';
      }).join('');

      return '' +
        '<div class="nav-group" data-cat="' + cat + '" data-collapsed="' + isShut + '">' +
          '<button class="nav-group-head" aria-expanded="' + !isShut + '">' +
            '<svg class="chev" viewBox="0 0 24 24" aria-hidden="true"><path d="M6 9l6 6 6-6"/></svg>' +
            '<span>' + cat + '</span>' +
          '</button>' +
          '<ul class="nav-list">' + items + '</ul>' +
        '</div>';
    }).join('');

    el.navTree.querySelectorAll('.nav-group-head').forEach(function (head) {
      head.addEventListener('click', function () {
        var group = head.parentElement;
        var cat = group.dataset.cat;
        var next = group.dataset.collapsed !== 'true';
        group.dataset.collapsed = String(next);
        head.setAttribute('aria-expanded', String(!next));
        var set = collapsedSet();
        if (next) set.add(cat); else set.delete(cat);
        saveCollapsed(set);
      });
    });
  }

  function markActiveNav(id) {
    el.navTree.querySelectorAll('a[data-page]').forEach(function (a) {
      var on = a.dataset.page === id;
      a.classList.toggle('active', on);
      if (on) {
        // A page reached by search may live in a collapsed group.
        var group = a.closest('.nav-group');
        if (group && group.dataset.collapsed === 'true') {
          group.dataset.collapsed = 'false';
          group.querySelector('.nav-group-head').setAttribute('aria-expanded', 'true');
          var set = collapsedSet();
          set.delete(group.dataset.cat);
          saveCollapsed(set);
        }
      }
    });
  }

  function closeNav() {
    document.body.classList.remove('nav-open');
    el.backdrop.hidden = true;
    el.navToggle.setAttribute('aria-expanded', 'false');
  }

  el.navToggle.addEventListener('click', function () {
    var open = !document.body.classList.contains('nav-open');
    document.body.classList.toggle('nav-open', open);
    el.backdrop.hidden = !open;
    el.navToggle.setAttribute('aria-expanded', String(open));
  });
  el.backdrop.addEventListener('click', closeNav);

  // -------------------------------------------------------------- rendering

  function decorateCode(root) {
    root.querySelectorAll('pre > code').forEach(function (code) {
      var pre = code.parentElement;
      if (pre.parentElement && pre.parentElement.classList.contains('codeblock')) return;

      var wrap = document.createElement('div');
      wrap.className = 'codeblock';
      pre.parentElement.insertBefore(wrap, pre);

      var head = document.createElement('div');
      head.className = 'code-head';

      var label = document.createElement('span');
      var lang = code.dataset.lang || 'cpp';
      label.textContent = code.dataset.title || ({
        cpp: 'C++', sql: 'SQL', bash: 'shell', cmake: 'CMake', text: 'output'
      }[lang] || lang);

      var copy = document.createElement('button');
      copy.className = 'copy-btn';
      copy.type = 'button';
      copy.textContent = 'Copy';
      copy.addEventListener('click', function () {
        var text = code.textContent;
        var done = function () {
          copy.textContent = 'Copied';
          copy.classList.add('done');
          setTimeout(function () {
            copy.textContent = 'Copy';
            copy.classList.remove('done');
          }, 1400);
        };
        if (navigator.clipboard && navigator.clipboard.writeText) {
          navigator.clipboard.writeText(text).then(done, function () { /* denied */ });
        } else {
          var ta = document.createElement('textarea');
          ta.value = text;
          document.body.appendChild(ta);
          ta.select();
          try { document.execCommand('copy'); done(); } catch (e) { /* ignore */ }
          document.body.removeChild(ta);
        }
      });

      head.appendChild(label);
      head.appendChild(copy);
      wrap.appendChild(head);
      wrap.appendChild(pre);
    });
  }

  function addAnchors(root) {
    root.querySelectorAll('h2[id], h3[id]').forEach(function (h) {
      var a = document.createElement('a');
      a.className = 'anchor';
      a.href = '#/' + currentId + '/' + h.id;
      a.textContent = '#';
      a.setAttribute('aria-label', 'Link to this section');
      h.appendChild(a);
    });
  }

  function wrapTables(root) {
    root.querySelectorAll('table').forEach(function (t) {
      if (t.parentElement.classList.contains('table-wrap')) return;
      var wrap = document.createElement('div');
      wrap.className = 'table-wrap';
      t.parentElement.insertBefore(wrap, t);
      wrap.appendChild(t);
    });
  }

  function buildToc(root) {
    var heads = root.querySelectorAll('h2[id], h3[id]');
    if (heads.length < 2) { el.toc.innerHTML = ''; return; }

    var items = Array.prototype.map.call(heads, function (h) {
      var text = h.childNodes[0] ? (h.childNodes[0].textContent || '').trim() : h.id;
      var cls = h.tagName === 'H3' ? ' class="lvl3"' : '';
      return '<li><a href="#/' + currentId + '/' + h.id + '"' + cls +
             ' data-anchor="' + h.id + '">' + text + '</a></li>';
    }).join('');

    el.toc.innerHTML = '<p class="toc-title">On this page</p><ul>' + items + '</ul>';
  }

  function buildPager(id) {
    var i = PAGES.findIndex(function (p) { return p.id === id; });
    var prev = i > 0 ? PAGES[i - 1] : null;
    var next = i >= 0 && i < PAGES.length - 1 ? PAGES[i + 1] : null;

    el.pager.innerHTML =
      (prev ? '<a class="prev" href="#/' + prev.id + '"><span class="dir">Previous</span>' + prev.title + '</a>' : '<span style="flex:1"></span>') +
      (next ? '<a class="next" href="#/' + next.id + '"><span class="dir">Next</span>' + next.title + '</a>' : '<span style="flex:1"></span>');
  }

  var currentId = null;
  var spyHeadings = [];

  function render(id, anchor) {
    var page = BY_ID[id] || BY_ID[PAGES[0].id];
    currentId = page.id;

    document.title = page.title + ' — Schemata documentation';
    el.page.innerHTML =
      '<h1>' + page.title + '</h1>' +
      (page.summary ? '<p class="lede">' + page.summary + '</p>' : '') +
      page.body;

    wrapTables(el.page);
    addAnchors(el.page);
    SchemataHighlight.highlightAll(el.page);
    decorateCode(el.page);
    buildToc(el.page);
    buildPager(page.id);
    markActiveNav(page.id);

    spyHeadings = Array.prototype.slice.call(el.page.querySelectorAll('h2[id], h3[id]'));

    if (anchor) {
      var target = document.getElementById(anchor);
      if (target) {
        // The sticky topbar would otherwise sit over the heading.
        var y = target.getBoundingClientRect().top + window.scrollY - 72;
        window.scrollTo({ top: y, behavior: 'auto' });
        updateSpy();
        return;
      }
    }
    window.scrollTo({ top: 0, behavior: 'auto' });
    updateSpy();
  }

  function updateSpy() {
    if (!spyHeadings.length) return;
    var best = spyHeadings[0];
    for (var i = 0; i < spyHeadings.length; i++) {
      if (spyHeadings[i].getBoundingClientRect().top <= 96) best = spyHeadings[i];
    }
    el.toc.querySelectorAll('a[data-anchor]').forEach(function (a) {
      a.classList.toggle('active', a.dataset.anchor === best.id);
    });
  }

  var spyTicking = false;
  window.addEventListener('scroll', function () {
    if (spyTicking) return;
    spyTicking = true;
    window.requestAnimationFrame(function () { updateSpy(); spyTicking = false; });
  }, { passive: true });

  // ---------------------------------------------------------------- routing

  function route() {
    var hash = window.location.hash.replace(/^#\/?/, '');
    var parts = hash.split('/');
    var id = parts[0] || PAGES[0].id;
    var anchor = parts[1] || '';
    render(id, anchor);
    closeNav();
    hideResults();
  }

  window.addEventListener('hashchange', route);

  // ----------------------------------------------------------------- search

  var activeResult = -1;

  function hideResults() {
    el.results.hidden = true;
    el.search.setAttribute('aria-expanded', 'false');
    activeResult = -1;
  }

  function showResults(hits) {
    if (!hits.length) {
      el.results.innerHTML = '<div class="sr-empty">Nothing matches that.</div>';
    } else {
      el.results.innerHTML = hits.map(function (h, i) {
        var href = '#/' + h.id + (h.anchor ? '/' + h.anchor : '');
        return '<a class="sr-item" role="option" data-i="' + i + '" href="' + href + '">' +
                 '<span class="sr-crumb">' + h.category + '</span>' +
                 '<div class="sr-title">' + h.titleHtml + '</div>' +
                 '<div class="sr-snippet">' + h.snippetHtml + '</div>' +
               '</a>';
      }).join('');
    }
    el.results.hidden = false;
    el.search.setAttribute('aria-expanded', 'true');
    activeResult = -1;
  }

  function moveActive(delta) {
    var items = el.results.querySelectorAll('.sr-item');
    if (!items.length) return;
    if (activeResult >= 0) items[activeResult].classList.remove('active');
    activeResult = (activeResult + delta + items.length) % items.length;
    items[activeResult].classList.add('active');
    items[activeResult].scrollIntoView({ block: 'nearest' });
  }

  var searchTimer = null;
  el.search.addEventListener('input', function () {
    clearTimeout(searchTimer);
    var q = el.search.value.trim();
    if (q.length < 2) { hideResults(); return; }
    searchTimer = setTimeout(function () {
      showResults(SchemataSearch.query(q, 12));
    }, 90);
  });

  el.search.addEventListener('keydown', function (e) {
    if (e.key === 'ArrowDown') { e.preventDefault(); moveActive(1); }
    else if (e.key === 'ArrowUp') { e.preventDefault(); moveActive(-1); }
    else if (e.key === 'Enter') {
      var items = el.results.querySelectorAll('.sr-item');
      var pick = activeResult >= 0 ? items[activeResult] : items[0];
      if (pick) { e.preventDefault(); window.location.hash = pick.getAttribute('href'); el.search.blur(); }
    } else if (e.key === 'Escape') {
      hideResults();
      el.search.blur();
    }
  });

  el.search.addEventListener('focus', function () {
    if (el.search.value.trim().length >= 2) {
      showResults(SchemataSearch.query(el.search.value.trim(), 12));
    }
  });

  document.addEventListener('click', function (e) {
    if (!e.target.closest('.search-wrap')) hideResults();
  });

  document.addEventListener('keydown', function (e) {
    var typing = /^(INPUT|TEXTAREA|SELECT)$/.test(document.activeElement.tagName);
    if (e.key === '/' && !typing) { e.preventDefault(); el.search.focus(); el.search.select(); }
    if ((e.key === 'k' || e.key === 'K') && (e.metaKey || e.ctrlKey)) {
      e.preventDefault(); el.search.focus(); el.search.select();
    }
  });

  // ------------------------------------------------------------------ start

  buildNav();
  SchemataSearch.build(PAGES);
  route();
})();
