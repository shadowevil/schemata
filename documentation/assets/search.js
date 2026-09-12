/* Full-text search over every page, built once at load.
 *
 * The corpus is a few hundred kilobytes of prose, so an inverted index would
 * be more machinery than the job needs: each page is flattened to plain text
 * once, and a query scans that. It stays under a millisecond, and there is no
 * index to keep in step with the content.
 */
(function (global) {
  'use strict';

  var records = [];

  function stripHtml(html) {
    var div = document.createElement('div');
    div.innerHTML = html;
    // Keep code samples: they are exactly what a reader searches for.
    return (div.textContent || '').replace(/\s+/g, ' ').trim();
  }

  /** Pull out h2/h3 headings so a hit can land on the right part of a page. */
  function sections(html) {
    var div = document.createElement('div');
    div.innerHTML = html;
    var found = [];
    var heads = div.querySelectorAll('h2[id], h3[id]');
    for (var i = 0; i < heads.length; i++) {
      found.push({ id: heads[i].id, title: (heads[i].textContent || '').trim() });
    }
    return found;
  }

  function build(pages) {
    records = pages.map(function (page) {
      var text = stripHtml(page.body);
      return {
        id: page.id,
        title: page.title,
        category: page.category,
        summary: page.summary || '',
        text: text,
        lower: text.toLowerCase(),
        titleLower: page.title.toLowerCase(),
        keywords: (page.keywords || []).join(' ').toLowerCase(),
        sections: sections(page.body)
      };
    });
  }

  function terms(query) {
    return query.toLowerCase().split(/[^a-z0-9_:<>&|!=+*.-]+/).filter(function (t) {
      return t.length > 1;
    });
  }

  function snippetAround(text, needle) {
    var at = text.toLowerCase().indexOf(needle);
    if (at < 0) return text.slice(0, 160);
    var start = Math.max(0, at - 60);
    var end = Math.min(text.length, at + needle.length + 110);
    return (start > 0 ? '…' : '') + text.slice(start, end) + (end < text.length ? '…' : '');
  }

  function mark(text, list) {
    var out = SchemataHighlight.escapeHtml(text);
    list.forEach(function (t) {
      var re = new RegExp('(' + t.replace(/[.*+?^${}()|[\]\\]/g, '\\$&') + ')', 'ig');
      out = out.replace(re, '<mark>$1</mark>');
    });
    return out;
  }

  /** Rank pages against a query. Title and keyword hits outrank body hits. */
  function query(text, limit) {
    var list = terms(text);
    if (!list.length) return [];

    var hits = [];

    records.forEach(function (rec) {
      var score = 0;
      var everyTerm = true;
      var best = null;

      list.forEach(function (t) {
        var inTitle = rec.titleLower.indexOf(t) >= 0;
        var inKeywords = rec.keywords.indexOf(t) >= 0;
        var bodyAt = rec.lower.indexOf(t);

        if (inTitle) score += 40;
        if (rec.titleLower === t) score += 60;
        if (inKeywords) score += 25;

        if (bodyAt >= 0) {
          // Diminishing returns: a word repeated forty times is not four
          // times as relevant as one repeated ten.
          var count = rec.lower.split(t).length - 1;
          score += Math.min(20, 4 + Math.log(count + 1) * 5);
          if (!best) best = t;
        } else if (!inTitle && !inKeywords) {
          everyTerm = false;
        }
      });

      if (!everyTerm || score === 0) return;

      // Prefer the nearest heading to the first body hit, so a result opens
      // where the words actually are.
      var anchor = '';
      if (best) {
        var at = rec.lower.indexOf(best);
        var before = rec.text.slice(0, at).toLowerCase();
        for (var s = rec.sections.length - 1; s >= 0; s--) {
          if (before.indexOf(rec.sections[s].title.toLowerCase()) >= 0) {
            anchor = rec.sections[s].id;
            break;
          }
        }
      }

      hits.push({
        id: rec.id,
        anchor: anchor,
        title: rec.title,
        category: rec.category,
        score: score,
        snippet: best ? snippetAround(rec.text, best) : rec.summary
      });
    });

    hits.sort(function (a, b) { return b.score - a.score; });
    return hits.slice(0, limit || 12).map(function (h) {
      h.titleHtml = mark(h.title, list);
      h.snippetHtml = mark(h.snippet, list);
      return h;
    });
  }

  global.SchemataSearch = { build: build, query: query };
})(window);
