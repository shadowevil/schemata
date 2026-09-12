# The Schemata documentation site

A single-page wiki covering every public type, function and enumeration, with
worked examples throughout. Static HTML, CSS and JavaScript: no build step, no
dependencies, no network access at runtime.

## Reading it

Open `index.html` over HTTP. It cannot be opened as a `file://` URL, because
the content is loaded as separate scripts and browsers refuse cross-origin
script loads from the filesystem.

```
python -m http.server 8777 --directory documentation
```

Then visit <http://localhost:8777>.

## Layout

| Path | What it is |
|---|---|
| `index.html` | The shell: topbar, sidebar, content region, table of contents. |
| `assets/style.css` | Every style, themed through CSS custom properties. |
| `assets/app.js` | Hash router, navigation, table of contents, scroll spy, theme. |
| `assets/search.js` | Client-side search over titles, summaries, keywords and body text. |
| `assets/highlight.js` | A small regex scanner for C++, SQL, Bash and plain text. |
| `assets/content/*.js` | The pages themselves, one file per category. |

## Adding or editing a page

Each content file pushes page objects onto `window.SCHEMATA_DOCS`:

```js
window.SCHEMATA_DOCS.push({
  id: 'queries',                    // the hash route: #/queries
  category: 'Data access',          // a sidebar group; see CATEGORY_ORDER in app.js
  title: 'Queries',
  summary: 'One sentence, shown under the title and in search results.',
  keywords: ['Query', 'where', 'take'],   // extra search terms
  body: String.raw`
<h2 id="section">A heading</h2>
<p>...</p>
`
});
```

Three rules, each of which has already broken the page once:

- **The body is a `String.raw` template, so it must contain no backtick and no
  `${`.** A backtick inside it ends the template and the file stops parsing,
  taking every page in it down. Write one as `&#96;`.
- **Give every `<h2>` and `<h3>` an `id`.** The table of contents, the scroll
  spy and every deep link are built from them.
- **Link between pages with the route, never a bare fragment.** `#/collations`
  goes to a page, `#/diff/silent` to a section of one. A bare `#silent` is read
  by the router as a page id and lands nowhere.

A new file also needs a `<script>` tag in `index.html`; the order of those tags
is the order pages appear within their category.

Available block classes: `note`, `tip`, `warn`, `danger-note` (each takes a
`<span class="note-title">`), `api` with `api-sig` and `api-body`, `pill` with
`pill-throws` / `pill-nodiscard` / `pill-header`, and `grid-cards` with `card`.
Tables are wrapped for horizontal scrolling automatically. Code goes in
`<pre><code data-lang="cpp">`, where `data-lang` is one of `cpp`, `sql`, `bash`
or `text`.
