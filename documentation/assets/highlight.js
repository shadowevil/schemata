/* A small syntax highlighter.
 *
 * Written rather than pulled from a CDN for the same reason the library ships
 * no vendor sources: this directory has to open from a file:// path, offline,
 * with nothing fetched. It is a scanner, not a parser -- it colours tokens and
 * makes no claim to understand the grammar.
 */
(function (global) {
  'use strict';

  var CPP_KEYWORDS = [
    'alignas','alignof','and','asm','auto','bool','break','case','catch','class',
    'concept','const','consteval','constexpr','constinit','const_cast','continue',
    'co_await','co_return','co_yield','decltype','default','delete','do','dynamic_cast',
    'else','enum','explicit','export','extern','false','final','for','friend','goto',
    'if','inline','mutable','namespace','new','noexcept','not','nullptr','operator',
    'or','override','private','protected','public','register','reinterpret_cast',
    'requires','return','sizeof','static','static_assert','static_cast','struct',
    'switch','template','this','thread_local','throw','true','try','typedef','typeid',
    'typename','union','using','virtual','void','volatile','while'
  ];

  var CPP_TYPES = [
    'char','char8_t','char16_t','char32_t','double','float','int','long','short',
    'signed','unsigned','wchar_t','size_t','ptrdiff_t','nullptr_t','byte',
    'int8_t','int16_t','int32_t','int64_t','uint8_t','uint16_t','uint32_t','uint64_t',
    'string','string_view','vector','optional','variant','span','array','map','set',
    'unique_ptr','shared_ptr','function','pair','tuple','ostream','istream',
    // Schemata's own vocabulary, so it reads as types rather than as plain words.
    'Model','Table','Column','Index','ForeignKey','Navigation','MemberKey','Collations',
    'Entity','EntityBuilder','ColumnBuilder','ForeignKeyBuilder','ColumnType','Dialect',
    'ReferentialAction','Value','ValueConverter','Blob','timestamp','date','Query',
    'QueryPlan','Predicate','ColumnExpr','Ordering','SqlFragment','ExprNode','Context',
    'Aggregate','AggregateOp','Agg','Assignment','Exists',
    'Transaction','Scope','ChangeTracker','EntityState','ConnectionPool','PoolOptions',
    'ConnectionFactory','Lease','Connection','Statement','SqliteOptions','MySqlOptions',
    'MariaDbOptions','SchemaDiff','SchemaOperation','OperationKind','Severity',
    'DiffOptions','EnsureResult','SchemaSnapshot','SnapshotTable','SnapshotColumn',
    'SnapshotIndex','SnapshotForeignKey','Migration','AppliedMigration','MigrateOptions',
    'MigrateResult','ServerVersion','GeneratedFile','Options','ColumnCollations',
    'error','database_error','connection_error','query_error','constraint_violation',
    'unique_violation','foreign_key_violation','not_null_violation','check_violation',
    'query_build_error','schema_error','migration_error'
  ];

  function words(list) {
    return new RegExp('\\b(?:' + list.join('|') + ')\\b', 'y');
  }

  var RULES = {
    cpp: [
      ['comment', /\/\/[^\n]*/y],
      ['comment', /\/\*[\s\S]*?\*\//y],
      ['pp',      /#[A-Za-z_]+/y],
      ['str',     /R"([^(]*)\([\s\S]*?\)\1"/y],
      ['str',     /"(?:[^"\\\n]|\\.)*"/y],
      ['str',     /'(?:[^'\\\n]|\\.)*'/y],
      ['num',     /\b(?:0[xXbB][0-9A-Fa-f']+|\d[\d'.]*(?:[eE][-+]?\d+)?)(?:[uUlLfF]+)?\b/y],
      ['key',     words(CPP_KEYWORDS)],
      ['type',    words(CPP_TYPES)],
      ['fn',      /\b[A-Za-z_]\w*(?=\s*[(<])/y],
      ['type',    /\b[A-Z]\w*\b/y],
      ['plain',   /\b[A-Za-z_]\w*\b/y],
      ['op',      /[-+*/%=<>!&|^~?:.,;]+/y]
    ],
    sql: [
      ['comment', /--[^\n]*/y],
      ['comment', /\/\*[\s\S]*?\*\//y],
      ['str',     /'(?:[^'\\]|''|\\.)*'/y],
      ['str',     /`[^`]*`/y],
      ['num',     /\b\d+(?:\.\d+)?\b/y],
      ['key',     /\b(?:ALTER|ADD|AND|AS|ASC|AUTOINCREMENT|AUTO_INCREMENT|BEGIN|BETWEEN|BY|CASCADE|CHECK|COLLATE|COLUMN|COMMIT|CONSTRAINT|CREATE|CURRENT_TIMESTAMP|DATABASE|DEFAULT|DELETE|DESC|DISTINCT|DROP|ELSE|END|EXISTS|FOR|FOREIGN|FROM|GROUP|HAVING|IF|IN|INDEX|INNER|INSERT|INTO|IS|JOIN|KEY|LEFT|LIKE|LIMIT|MODIFY|NOT|NULL|OFFSET|ON|OR|ORDER|PRAGMA|PRIMARY|REFERENCES|RENAME|REPLACE|RESTRICT|ROLLBACK|ROW|SELECT|SET|TABLE|THEN|TO|TRANSACTION|TRIGGER|UNION|UNIQUE|UPDATE|USING|VALUES|WHEN|WHERE|WITH)\b/yi],
      ['type',    /\b(?:BIGINT|BINARY|BLOB|BOOLEAN|CHAR|DATE|DATETIME|DECIMAL|DOUBLE|ENUM|FLOAT|INT|INTEGER|LONGBLOB|LONGTEXT|MEDIUMBLOB|MEDIUMTEXT|NUMERIC|REAL|SMALLINT|TEXT|TIMESTAMP|TINYINT|UNSIGNED|VARBINARY|VARCHAR)\b/yi],
      ['plain',   /\b[A-Za-z_]\w*\b/y],
      ['op',      /[-+*/%=<>!,;().]+/y]
    ],
    bash: [
      ['comment', /#[^\n]*/y],
      ['str',     /"(?:[^"\\]|\\.)*"/y],
      ['str',     /'[^']*'/y],
      ['key',     /\b(?:cd|cmake|ctest|export|git|if|then|fi|for|do|done|make|ninja|set|sudo)\b/y],
      ['fn',      /(?:^|\n)\s*[A-Za-z_][\w.-]*/y],
      ['op',      /--?[A-Za-z][\w-]*/y],
      ['plain',   /\b[A-Za-z_]\w*\b/y]
    ],
    cmake: [
      ['comment', /#[^\n]*/y],
      ['str',     /"(?:[^"\\]|\\.)*"/y],
      ['fn',      /\b[a-z_]+(?=\s*\()/y],
      ['key',     /\b(?:PRIVATE|PUBLIC|INTERFACE|REQUIRED|CONFIG|STATIC|SHARED|ON|OFF|TRUE|FALSE)\b/y],
      ['type',    /\$\{[^}]*\}/y],
      ['num',     /\b\d+(?:\.\d+)*\b/y],
      ['plain',   /\b[A-Za-z_]\w*\b/y]
    ],
    text: []
  };

  function escapeHtml(s) {
    return s.replace(/[&<>]/g, function (c) {
      return c === '&' ? '&amp;' : c === '<' ? '&lt;' : '&gt;';
    });
  }

  /** Colour `source` as `lang`, returning HTML. */
  function highlight(source, lang) {
    var rules = RULES[lang] || RULES.text;
    if (!rules.length) return escapeHtml(source);

    var out = '';
    var i = 0;
    var n = source.length;

    while (i < n) {
      var matched = false;

      for (var r = 0; r < rules.length; r++) {
        var kind = rules[r][0];
        var re = rules[r][1];
        re.lastIndex = i;
        var m = re.exec(source);
        if (m && m.index === i && m[0].length > 0) {
          var text = escapeHtml(m[0]);
          out += kind === 'plain' ? text : '<span class="tok-' + kind + '">' + text + '</span>';
          i += m[0].length;
          matched = true;
          break;
        }
      }

      if (!matched) {
        out += escapeHtml(source[i]);
        i++;
      }
    }
    return out;
  }

  /** Find every <pre><code data-lang> under `root` and colour it. */
  function highlightAll(root) {
    var blocks = root.querySelectorAll('pre > code');
    for (var i = 0; i < blocks.length; i++) {
      var code = blocks[i];
      if (code.dataset.highlighted === 'yes') continue;
      var lang = code.dataset.lang || 'cpp';
      code.innerHTML = highlight(code.textContent, lang);
      code.dataset.highlighted = 'yes';
    }
  }

  global.SchemataHighlight = { highlight: highlight, highlightAll: highlightAll, escapeHtml: escapeHtml };
})(window);
