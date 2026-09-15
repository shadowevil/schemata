window.SCHEMATA_DOCS = window.SCHEMATA_DOCS || [];

/* ===================================================================== *
 * Types and values
 * ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'types',
  category: 'Types and values',
  title: 'Column types',
  summary: 'The ColumnType enum, what each renders as on every engine, and the constants that decide where one type stops and the next begins.',
  keywords: ['ColumnType', 'type', 'INT', 'BIGINT', 'VARCHAR', 'TEXT', 'BLOB', 'DECIMAL', 'DATETIME',
             'affinity', 'unsigned', 'is_integer', 'is_unsigned', 'integer_width', 'to_string',
             'max_varchar_length', 'LONGTEXT', 'MEDIUMTEXT', 'precision', 'scale'],
  body: String.raw`
<h2 id="pivot">The pivot of the type system</h2>

<p>C++ types do not map to SQL types. They map to a <code>ColumnType</code>, and a
<code>ColumnType</code> maps to SQL. Neither end knows about the other: a
<code>ValueConverter</code> names a <code>ColumnType</code> and has no idea which engine
it will end up on, and <code>column_type_sql()</code> renders a <code>ColumnType</code>
and has no idea what C++ type produced it.</p>

<p>That is one indirection, and it buys the thing the whole library rests on. Adding an
engine means writing one <code>switch</code>. Adding a storable C++ type means writing one
converter. Neither touches the other.</p>

<pre><code data-lang="cpp"><span class="tok-comment">// std::optional&lt;std::int32_t&gt;  ->  ColumnType::int32 (nullable)
//                              ->  "INT" on MySQL
//                              ->  "INTEGER" on SQLite</span></code></pre>

<h2 id="enum">enum class ColumnType</h2>

<div class="api">
  <div class="api-sig">enum class schemata::ColumnType {
    boolean,
    int8, int16, int32, int64,
    uint8, uint16, uint32, uint64,
    real32, real,
    decimal,
    text, blob, timestamp, date,
};</div>
  <div class="api-body">
    <p>Sixteen storage classes, engine-independent. Declared in
    <code>&lt;schemata/core/types.h&gt;</code>.</p>
    <p><strong>The order is load-bearing.</strong> Widening is decided by comparing
    enumerators, so anything inserted later has to keep the narrowest-first runs intact.
    The signed and unsigned runs are separate rather than interleaved, because a
    signed-to-unsigned change is never a widening in either direction &mdash; each can hold
    values the other cannot.</p>
  </div>
</div>

<h2 id="rendering">What each type renders as</h2>

<div class="table-wrap">
<table>
<thead><tr><th>ColumnType</th><th>MySQL / MariaDB</th><th>SQLite</th><th>Notes</th></tr></thead>
<tbody>
<tr><td><code>boolean</code></td><td><code>TINYINT(1)</code></td><td><code>INTEGER</code></td>
    <td>The display width is not cosmetic: it is how <code>information_schema</code>
        distinguishes a boolean from a genuine <code>TINYINT</code>, so the differ
        depends on it.</td></tr>
<tr><td><code>int8</code></td><td><code>TINYINT</code></td><td><code>INTEGER</code></td><td></td></tr>
<tr><td><code>int16</code></td><td><code>SMALLINT</code></td><td><code>INTEGER</code></td><td></td></tr>
<tr><td><code>int32</code></td><td><code>INT</code></td><td><code>INTEGER</code></td><td></td></tr>
<tr><td><code>int64</code></td><td><code>BIGINT</code></td><td><code>INTEGER</code></td><td></td></tr>
<tr><td><code>uint8</code>&hellip;<code>uint64</code></td><td><code>&hellip; UNSIGNED</code></td><td><code>INTEGER</code> + <code>CHECK</code></td>
    <td>SQLite has one integer type and no unsigned form, so the range is enforced with a
        <code>CHECK</code> the emitter adds.</td></tr>
<tr><td><code>real32</code></td><td><code>FLOAT</code></td><td><code>REAL</code></td><td></td></tr>
<tr><td><code>real</code></td><td><code>DOUBLE</code></td><td><code>REAL</code></td><td></td></tr>
<tr><td><code>decimal</code></td><td><code>DECIMAL(p,s)</code></td><td><code>DECIMAL(p,s)</code></td>
    <td>Both parts always spelled out. A bare <code>DECIMAL</code> means
        <code>(10,0)</code>, which is a different column from one whose scale was merely
        left unsaid &mdash; and the difference is every digit after the point.</td></tr>
<tr><td><code>text</code></td><td><code>VARCHAR(n)</code> / <code>TEXT</code> family / <code>ENUM(&hellip;)</code></td>
    <td><code>VARCHAR(n)</code> / <code>TEXT</code></td>
    <td>See <a href="#/types/text-sizing">below</a>.</td></tr>
<tr><td><code>blob</code></td><td><code>VARBINARY(n)</code> / <code>BLOB</code> family</td><td><code>BLOB</code></td>
    <td>SQLite stores what it is handed; a declared length has nowhere to go there.</td></tr>
<tr><td><code>timestamp</code></td><td><code>DATETIME(6)</code></td><td><code>TEXT</code></td>
    <td><code>DATETIME</code> rather than <code>TIMESTAMP</code>, which converts to the
        session time zone and is therefore not reproducible.</td></tr>
<tr><td><code>date</code></td><td><code>DATE</code></td><td><code>TEXT</code></td><td></td></tr>
</tbody>
</table>
</div>

<div class="note">
  <span class="note-title">Why SQLite gets one spelling for eight integer types</span>
  <p>SQLite has a single signed 64-bit <code>INTEGER</code> and derives affinity from the
  declared text. Writing <code>SMALLINT</code> or <code>INT UNSIGNED</code> there would
  change nothing about what is stored while inviting the next reader to believe otherwise.
  The range is enforced where it can be &mdash; with a <code>CHECK</code> &mdash; and the
  type text says what is true.</p>
</div>

<h2 id="text-sizing">How a declared length picks a type</h2>

<p>A <code>max_length</code> is a promise about content, not a choice of type. You say how
long a value can be; the engine picks somewhere to put it. On the MySQL family a row is
capped at 65535 bytes and utf8mb4 spends four bytes a character, so above a certain length
a <code>VARCHAR</code> is simply not available.</p>

<div class="table-wrap">
<table>
<thead><tr><th>max_length</th><th>text renders as</th><th>blob renders as</th></tr></thead>
<tbody>
<tr><td>absent</td><td><code>TEXT</code></td><td><code>BLOB</code></td></tr>
<tr><td>&le; 255</td><td><code>VARCHAR(n)</code> &mdash; or <code>CHAR(n)</code> with <code>fixed_length()</code></td><td><code>VARBINARY(n)</code> &mdash; or <code>BINARY(n)</code> with <code>fixed_length()</code></td></tr>
<tr><td>&le; 16383</td><td><code>VARCHAR(n)</code></td><td><code>VARBINARY(n)</code></td></tr>
<tr><td>&le; 65535</td><td><code>TEXT</code></td><td><code>VARBINARY(n)</code></td></tr>
<tr><td>&le; 16777215</td><td><code>MEDIUMTEXT</code></td><td><code>MEDIUMBLOB</code></td></tr>
<tr><td>beyond</td><td><code>LONGTEXT</code></td><td><code>LONGBLOB</code></td></tr>
</tbody>
</table>
</div>

<p>This is what makes a scaffolded <code>LONGTEXT</code> render back as
<code>LONGTEXT</code> instead of silently truncating to 64KB. On SQLite the length is
documentation rather than a constraint &mdash; <code>VARCHAR(n)</code> and
<code>TEXT</code> both carry TEXT affinity &mdash; but it is emitted anyway, because it is
what the model says and it survives into a later scaffold.</p>

<div class="note">
  <span class="note-title">TINYTEXT is never emitted</span>
  <p>Anything short enough for <code>TINYTEXT</code> is short enough for a
  <code>VARCHAR</code>, which is cheaper to index and can carry a default. The reader still
  recognises one, because a scaffolded schema may well contain some.</p>
</div>

<h2 id="constants">Constants</h2>

<div class="api">
  <div class="api-sig">inline constexpr int max_varchar_length       = 16383;
inline constexpr int max_tinytext_length     = 255;
inline constexpr int max_text_length         = 65535;
inline constexpr int max_mediumtext_length   = 16777215;
inline constexpr int default_timestamp_precision = 6;
inline constexpr int default_decimal_precision   = 10;
inline constexpr int max_exact_decimal_digits    = 15;
inline constexpr int max_declarable_length   = 2147483647;</div>
  <div class="api-body">
    <ul>
      <li><code>max_varchar_length</code> &mdash; where a declared length stops meaning
          <code>VARCHAR(n)</code> and starts selecting a size variant. Not a Schemata
          limit: the server refuses <code>VARCHAR(20000)</code> outright.</li>
      <li><code>default_timestamp_precision</code> &mdash; six, because that is the finest
          the MySQL family offers and what <code>schemata::timestamp</code> holds.
          Declaring less is a deliberate narrowing.</li>
      <li><code>default_decimal_precision</code> &mdash; the MySQL family's own default for
          a bare <code>DECIMAL</code>, repeated here so a model and a server that both left
          it unsaid agree about what they meant.</li>
      <li><code>max_exact_decimal_digits</code> &mdash; fifteen. A value travels through a
          <code>double</code>, which stops being reversible past fifteen significant
          decimal digits, so <code>validate()</code> refuses a wider column rather than
          storing one that does not come back.</li>
      <li><code>max_declarable_length</code> &mdash; the point at which Schemata stops
          counting and asks for the largest type there is. A column read back as
          <code>LONGTEXT</code> reports this length, and a column declared this long renders
          as <code>LONGTEXT</code>, so the round trip closes.</li>
    </ul>
  </div>
</div>

<h2 id="predicates">Type predicates</h2>

<div class="api">
  <div class="api-sig">constexpr bool is_integer(ColumnType) noexcept;
constexpr bool is_unsigned(ColumnType) noexcept;
constexpr int  integer_width(ColumnType) noexcept;
constexpr std::string_view to_string(ColumnType) noexcept;</div>
  <div class="api-body">
    <p><code>is_integer</code> is true for the eight integer types and <strong>false for
    <code>boolean</code></strong>, which is stored as one but is not one.</p>
    <p><code>integer_width</code> gives the byte width used to decide widening, and zero for
    everything that is not an integer.</p>
    <p><code>to_string</code> gives the lower-case enumerator name &mdash;
    <code>"int32"</code>, <code>"text"</code> &mdash; and is what every diagnostic in the
    library prints.</p>
  </div>
</div>

<pre><code data-lang="cpp">static_assert(schemata::is_integer(schemata::ColumnType::uint16));
static_assert(!schemata::is_integer(schemata::ColumnType::boolean));
static_assert(schemata::integer_width(schemata::ColumnType::int64) == 8);
static_assert(schemata::to_string(schemata::ColumnType::decimal) == "decimal");</code></pre>

<h2 id="actions">enum class ReferentialAction</h2>

<div class="api">
  <div class="api-sig">enum class schemata::ReferentialAction {
    no_action, restrict_, cascade, set_null, set_default,
};

constexpr std::string_view to_sql(ReferentialAction) noexcept;</div>
  <div class="api-body">
    <p>What a foreign key does when the referenced row goes away. The trailing underscore on
    <code>restrict_</code> is there because <code>restrict</code> is a keyword in C.</p>
    <p>Two of these are engine-specific traps that <a href="#/validation"><code>validate()</code></a>
    catches for you: InnoDB parses <code>SET DEFAULT</code> and then rejects it, and
    <code>SET NULL</code> against a non-nullable column fails at write time rather than at
    migration time.</p>
  </div>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'values',
  category: 'Types and values',
  title: 'Value, timestamps and dates',
  summary: 'The six-alternative variant every column value travels in, and the fixed datetime format shared by all three engines.',
  keywords: ['Value', 'variant', 'is_null', 'as_text', 'as_int64', 'as_uint64', 'as_blob', 'kind',
             'timestamp', 'date', 'Blob', 'format_timestamp', 'parse_timestamp', 'format_date',
             'parse_date', 'null', 'monostate'],
  body: String.raw`
<h2 id="value">schemata::Value</h2>

<p>One column value in transit between an entity field and a statement. Every write
goes out as a <code>Value</code>; every read comes back as one.</p>

<div class="api">
  <div class="api-sig">class schemata::Value {
    using Storage = std::variant&lt;std::monostate,   <span class="tok-comment">// null</span>
                                 bool,
                                 std::int64_t,
                                 std::uint64_t,
                                 double,
                                 std::string,
                                 Blob&gt;;
};</div>
  <div class="api-body">
    <p>Six alternatives plus null &mdash; not eight. <code>timestamp</code> and
    <code>date</code> are carried as text rather than as kinds of their own.</p>
  </div>
</div>

<div class="note">
  <span class="note-title">Why dates are text in the variant</span>
  <p>Because a single rendering works everywhere.
  <code>YYYY-MM-DD HH:MM:SS.ffffff</code> is what MySQL and MariaDB parse into
  <code>DATETIME(6)</code>, and it is also what SQLite stores as <code>TEXT</code>, where it
  has the useful property of sorting correctly as a string. One format, no dialect
  parameter, no per-driver date handling.</p>
</div>

<h3 id="value-construct">Constructing</h3>

<pre><code data-lang="cpp">schemata::Value null;                                 <span class="tok-comment">// null</span>
schemata::Value explicit_null{nullptr};                <span class="tok-comment">// null, said out loud</span>
schemata::Value flag{true};
schemata::Value count{std::int64_t{42}};
schemata::Value big{std::uint64_t{18446744073709551615ull}};
schemata::Value ratio{0.5};
schemata::Value name{"ada"};                           <span class="tok-comment">// const char*, string_view, string</span>
schemata::Value bytes{schemata::Blob{std::byte{0x7f}}};</code></pre>

<div class="warn">
  <span class="note-title">uint64 is its own alternative on purpose</span>
  <p>The top of its range is not a signed 64-bit value at all. Folding it into
  <code>int64_t</code> would make a large <code>uint64</code> indistinguishable from a
  negative number the moment it was stored, and the drivers could no longer tell the server
  which one it is.</p>
</div>

<h3 id="value-read">Reading</h3>

<div class="api">
  <div class="api-sig">bool               is_null() const noexcept;
ColumnType         kind() const;            <span class="tok-comment">// meaningless when null</span>
const Storage&amp;     storage() const noexcept;

bool               as_bool() const;
std::int64_t       as_int64() const;
std::uint64_t      as_uint64() const;
double             as_real() const;
const std::string&amp; as_text() const;
const Blob&amp;        as_blob() const;

bool operator==(const Value&amp;) const = default;</div>
  <div class="api-body">
    <p>Each accessor throws <code>std::bad_variant_access</code> on a mismatch, which is a
    programmer error rather than a runtime condition: the model says what a column holds.</p>
    <p><code>as_uint64()</code> is the one that reads <em>either</em> integer alternative. A
    <code>uint64</code> column read back off the wire arrives as a signed 64-bit value whose
    bit pattern is already right, so reinterpreting it is the correct reading rather than a
    workaround &mdash; there is nowhere else for the top of the range to have gone.</p>
  </div>
</div>

<div class="tip">
  <span class="note-title">Equality is by alternative and content</span>
  <p>So a null never equals a zero, an empty string or an empty blob. That is what the
  <a href="#/tracking">change tracker's</a> dirty check rests on: a field set back to
  <code>std::nullopt</code> is a real change, not a no-op.</p>
</div>

<h2 id="aliases">timestamp, date and Blob</h2>

<div class="api">
  <div class="api-sig">using schemata::timestamp = std::chrono::sys_time&lt;std::chrono::microseconds&gt;;
using schemata::date      = std::chrono::year_month_day;
using schemata::Blob      = std::vector&lt;std::byte&gt;;</div>
  <div class="api-body">
    <p>Two aliases and one vector. They exist because the underlying spellings are
    unreasonable to type, not because Schemata wants types of its own &mdash; every one of
    these is a standard-library type, and anything that accepts a
    <code>std::chrono::sys_time</code> accepts a <code>schemata::timestamp</code>.</p>
    <p>Microseconds rather than the <code>system_clock</code> default, because that is what
    the storage can actually hold: <code>DATETIME(6)</code> is the finest MySQL offers, and
    pretending to nanoseconds would silently truncate on every write.</p>
    <p><code>Blob</code> is <code>std::byte</code> rather than <code>char</code>, so binary
    and text can never be confused at the boundary.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-pp">#include</span> <span class="tok-str">&lt;schemata/core/types.h&gt;</span>

struct Session {
    std::int64_t          id{};
    schemata::timestamp   created_at{};
    std::optional&lt;schemata::date&gt; expires_on{};
    schemata::Blob        token{};
};

<span class="tok-comment">// Now, as a schemata::timestamp:</span>
auto now = std::chrono::time_point_cast&lt;std::chrono::microseconds&gt;(
    std::chrono::system_clock::now());</code></pre>

<h2 id="datetime">Rendering and parsing</h2>

<div class="api">
  <div class="api-sig">std::string format_timestamp(timestamp value);   <span class="tok-comment">// YYYY-MM-DD HH:MM:SS.ffffff</span>
std::string format_date(date value);             <span class="tok-comment">// YYYY-MM-DD</span>

timestamp   parse_timestamp(std::string_view text);
date        parse_date(std::string_view text);</div>
  <div class="api-body">
    <p>Shared by both drivers rather than reimplemented in each. Always UTC, always six
    fractional digits on output.</p>
    <p>The parsers are more forgiving than the formatters, deliberately:
    <code>parse_timestamp</code> accepts a <code>T</code> separator as well as a space, and a
    fractional part of any length or none, because that is the range of what the three
    engines actually hand back. <code>parse_date</code> ignores any time part that follows.</p>
    <p>Both throw <a href="#/errors">conversion_error</a> on text that is not a
    timestamp or date, so a value stored by other code that cannot be read back is caught by
    any handler for <code>schemata::error</code>. <span class="pill pill-throws">throws</span></p>
  </div>
</div>

<div class="note">
  <span class="note-title">Hand-rolled, not std::chrono::parse</span>
  <p>Support for <code>std::chrono::parse</code> is uneven across the standard libraries this
  targets, and its flexibility is not wanted here: the format is fixed, and anything else is a
  defect rather than a variation to accommodate.</p>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'converters',
  category: 'Types and values',
  title: 'ValueConverter and custom types',
  summary: 'The trait that decides how a C++ type is stored, every built-in specialisation, and how to add your own.',
  keywords: ['ValueConverter', 'Storable', 'concept', 'converter', 'custom type', 'enum',
             'optional', 'nullable', 'column_type', 'to_value', 'from_value', 'UUID', 'JSON',
             'specialisation', 'extension point'],
  body: String.raw`
<h2 id="trait">The trait</h2>

<div class="api">
  <div class="api-sig">template &lt;typename T, typename Enable = void&gt;
struct schemata::ValueConverter;   <span class="tok-comment">// primary template deliberately undefined</span></div>
  <div class="api-body">
    <p>How a C++ type becomes a column value and back. The primary template has no
    definition, so a field whose type has no converter is a <strong>compile error naming
    that type</strong>, rather than a silent fallback to something wrong.</p>
  </div>
</div>

<p>Every specialisation provides the same four members:</p>

<div class="table-wrap">
<table>
<thead><tr><th>Member</th><th>Signature</th><th>Says</th></tr></thead>
<tbody>
<tr><td><code>column_type()</code></td><td><code>static constexpr ColumnType</code></td>
    <td>Which storage class this type lives in.</td></tr>
<tr><td><code>nullable()</code></td><td><code>static constexpr bool</code></td>
    <td>Whether the column can hold NULL. Only <code>std::optional&lt;T&gt;</code> says true.</td></tr>
<tr><td><code>to_value()</code></td><td><code>static Value to_value(const T&amp;)</code></td>
    <td>On the way out, to a statement parameter.</td></tr>
<tr><td><code>from_value()</code></td><td><code>static void from_value(const Value&amp;, T&amp;)</code></td>
    <td>On the way back, into an entity field.</td></tr>
</tbody>
</table>
</div>

<h2 id="storable">The Storable concept</h2>

<div class="api">
  <div class="api-sig">template &lt;typename T&gt;
concept schemata::Storable = requires(const T&amp; value, Value v, T&amp; out) {
    { ValueConverter&lt;T&gt;::column_type() } -&gt; std::same_as&lt;ColumnType&gt;;
    { ValueConverter&lt;T&gt;::nullable() }    -&gt; std::same_as&lt;bool&gt;;
    { ValueConverter&lt;T&gt;::to_value(value) } -&gt; std::same_as&lt;Value&gt;;
    ValueConverter&lt;T&gt;::from_value(v, out);
};</div>
  <div class="api-body">
    <p>What <code>prop()</code> and <code>key()</code> constrain on. A field of an unstorable
    type fails at the call site with a message about the constraint, instead of somewhere
    deep inside a template instantiation.</p>
  </div>
</div>

<h2 id="builtins">Built-in specialisations</h2>

<div class="table-wrap">
<table>
<thead><tr><th>C++ type</th><th>ColumnType</th><th>Note</th></tr></thead>
<tbody>
<tr><td><code>bool</code></td><td><code>boolean</code></td>
    <td>Reads back from either a bool or an integer, because SQLite and MySQL both store one
        as an integer and a driver that fetched it as one hands over an
        <code>int64</code>.</td></tr>
<tr><td><code>std::int8_t</code> &hellip; <code>std::int64_t</code></td><td><code>int8</code> &hellip; <code>int64</code></td><td></td></tr>
<tr><td><code>std::uint8_t</code> &hellip; <code>std::uint32_t</code></td><td><code>uint8</code> &hellip; <code>uint32</code></td><td></td></tr>
<tr><td><code>std::uint64_t</code></td><td><code>uint64</code></td>
    <td>The one integer type C++ has and the storage does not &mdash; see below.</td></tr>
<tr><td><code>float</code></td><td><code>real32</code></td><td></td></tr>
<tr><td><code>double</code></td><td><code>real</code></td><td></td></tr>
<tr><td><code>std::string</code></td><td><code>text</code></td><td></td></tr>
<tr><td><code>schemata::Blob</code></td><td><code>blob</code></td><td></td></tr>
<tr><td><code>schemata::timestamp</code></td><td><code>timestamp</code></td><td>Stored via <code>format_timestamp</code>.</td></tr>
<tr><td><code>schemata::date</code></td><td><code>date</code></td><td>Stored via <code>format_date</code>.</td></tr>
<tr><td><code>std::optional&lt;T&gt;</code></td><td><em>T's</em></td><td>Nullable. Composed, not enumerated.</td></tr>
<tr><td>any <code>enum</code></td><td><code>int32</code> or <code>int64</code></td>
    <td>By underlying width. Constrained partial specialisation.</td></tr>
</tbody>
</table>
</div>

<div class="warn">
  <span class="note-title">uint64 above 2<sup>63</sup> on SQLite</span>
  <p>Values above 2<sup>63</sup> are representable on the MySQL family and are not on SQLite,
  where <code>INTEGER</code> is signed 64-bit and there is no wider one. The SQLite driver
  <strong>refuses</strong> such a value rather than storing a wrapped bit pattern that would
  read back as a negative number.</p>
</div>

<h2 id="nullability">Nullability comes from the C++ type</h2>

<p>There is no <code>.nullable()</code> on <code>ColumnBuilder</code>, and that is
deliberate. A column is nullable exactly when its field is a
<code>std::optional&lt;T&gt;</code>, so the two can never disagree &mdash; and the compiler
makes you handle the empty case at the one place it matters.</p>

<pre><code data-lang="cpp">struct User {
    std::int64_t                 id{};
    std::string                  email{};      <span class="tok-comment">// NOT NULL</span>
    std::optional&lt;std::string&gt;   nickname{};   <span class="tok-comment">// NULL allowed</span>
};</code></pre>

<h2 id="custom">Writing a converter</h2>

<p>This is the extension point that lets Schemata handle your types without inventing
library types for them. Specialise the trait anywhere the specialisation will be visible at
the <code>describe()</code> that uses it.</p>

<h3 id="custom-enum">An enum stored as text</h3>

<p>Enums already store as their underlying integer with no ceremony. Specialise explicitly
to store one as text instead &mdash; an explicit specialisation is more specialised than the
constrained partial one, so it wins.</p>

<pre><code data-lang="cpp">enum class Role { member, moderator, admin };

<span class="tok-key">constexpr</span> std::string_view to_string(Role r) {
    <span class="tok-key">switch</span> (r) {
        <span class="tok-key">case</span> Role::member:    <span class="tok-key">return</span> <span class="tok-str">"member"</span>;
        <span class="tok-key">case</span> Role::moderator: <span class="tok-key">return</span> <span class="tok-str">"moderator"</span>;
        <span class="tok-key">case</span> Role::admin:     <span class="tok-key">return</span> <span class="tok-str">"admin"</span>;
    }
    <span class="tok-key">return</span> <span class="tok-str">"member"</span>;
}

<span class="tok-key">template</span> &lt;&gt; <span class="tok-key">struct</span> schemata::ValueConverter&lt;Role&gt; {
    <span class="tok-key">static</span> <span class="tok-key">constexpr</span> ColumnType column_type() noexcept { <span class="tok-key">return</span> ColumnType::text; }
    <span class="tok-key">static</span> <span class="tok-key">constexpr</span> <span class="tok-key">bool</span> nullable() noexcept { <span class="tok-key">return</span> <span class="tok-key">false</span>; }

    <span class="tok-key">static</span> Value to_value(Role r) { <span class="tok-key">return</span> Value{std::string{to_string(r)}}; }

    <span class="tok-key">static</span> <span class="tok-key">void</span> from_value(<span class="tok-key">const</span> Value&amp; v, Role&amp; out) {
        <span class="tok-key">if</span> (v.is_null()) { out = Role::member; <span class="tok-key">return</span>; }
        <span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; s = v.as_text();
        out = s == <span class="tok-str">"admin"</span>     ? Role::admin
            : s == <span class="tok-str">"moderator"</span> ? Role::moderator
                                  : Role::member;
    }
};</code></pre>

<p>Pair it with <a href="#/columns"><code>one_of()</code></a> so the database enforces the
same set the C++ type does:</p>

<pre><code data-lang="cpp">SCH_PROP(e, role).one_of({"member", "moderator", "admin"}).default_sql("'member'");</code></pre>

<h3 id="custom-uuid">A UUID stored as a fixed-length blob</h3>

<pre><code data-lang="cpp">struct Uuid { std::array&lt;std::byte, 16&gt; bytes{}; };

<span class="tok-key">template</span> &lt;&gt; <span class="tok-key">struct</span> schemata::ValueConverter&lt;Uuid&gt; {
    <span class="tok-key">static</span> <span class="tok-key">constexpr</span> ColumnType column_type() noexcept { <span class="tok-key">return</span> ColumnType::blob; }
    <span class="tok-key">static</span> <span class="tok-key">constexpr</span> <span class="tok-key">bool</span> nullable() noexcept { <span class="tok-key">return</span> <span class="tok-key">false</span>; }

    <span class="tok-key">static</span> Value to_value(<span class="tok-key">const</span> Uuid&amp; u) {
        <span class="tok-key">return</span> Value{Blob(u.bytes.begin(), u.bytes.end())};
    }

    <span class="tok-key">static</span> <span class="tok-key">void</span> from_value(<span class="tok-key">const</span> Value&amp; v, Uuid&amp; out) {
        out = {};
        <span class="tok-key">if</span> (v.is_null()) { <span class="tok-key">return</span>; }
        <span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; b = v.as_blob();
        std::copy_n(b.begin(), std::min&lt;std::size_t&gt;(b.size(), 16), out.bytes.begin());
    }
};</code></pre>

<pre><code data-lang="cpp">SCH_KEY(e, id).max_length(16).fixed_length();   <span class="tok-comment">// BINARY(16)</span></code></pre>

<h3 id="custom-json">A JSON document stored as text</h3>

<pre><code data-lang="cpp">struct Json { std::string raw; };

<span class="tok-key">template</span> &lt;&gt; <span class="tok-key">struct</span> schemata::ValueConverter&lt;Json&gt; {
    <span class="tok-key">static</span> <span class="tok-key">constexpr</span> ColumnType column_type() noexcept { <span class="tok-key">return</span> ColumnType::text; }
    <span class="tok-key">static</span> <span class="tok-key">constexpr</span> <span class="tok-key">bool</span> nullable() noexcept { <span class="tok-key">return</span> <span class="tok-key">false</span>; }
    <span class="tok-key">static</span> Value to_value(<span class="tok-key">const</span> Json&amp; j) { <span class="tok-key">return</span> Value{j.raw}; }
    <span class="tok-key">static</span> <span class="tok-key">void</span> from_value(<span class="tok-key">const</span> Value&amp; v, Json&amp; out) {
        out.raw = v.is_null() ? std::string{} : v.as_text();
    }
};</code></pre>

<div class="tip">
  <span class="note-title">Give a JSON column a binary collation</span>
  <p>A document compared case-insensitively is a document whose keys collide. Declare a
  <code>bin</code> alias and wear it: <code>SCH_PROP(e, payload).collation("bin")</code>.
  See <a href="#/collations">Collations</a>.</p>
</div>

<h3 id="custom-rules">Rules for a converter</h3>

<ul>
  <li><strong><code>from_value</code> must handle null</strong> even for a non-nullable
      type. A column can be null on a row written before the constraint existed, or read
      through an outer join.</li>
  <li><strong>Both directions must agree.</strong> <code>from_value(to_value(x), y)</code>
      has to give back <code>x</code>, or the change tracker will report a row as dirty
      every time it is loaded.</li>
  <li><strong>Do not specialise for <code>std::optional&lt;YourType&gt;</code>.</strong> The
      composed specialisation already wraps yours and gets nullability right.</li>
  <li><strong>Keep it free of engine knowledge.</strong> A converter names a
      <code>ColumnType</code>; which engine that ends up on is not its business.</li>
</ul>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'collations',
  category: 'Types and values',
  title: 'Collations',
  summary: 'Declaring collations as named aliases resolved per dialect, why Schemata ships no mappings, and what it does about the ones you never declared.',
  keywords: ['collation', 'COLLATE', 'utf8mb4', 'NOCASE', 'BINARY', 'case-insensitive',
             'case sensitive', 'alias', 'Collations', 'Model::collation', 'sorting',
             'comparison', 'accent', 'ci', 'bin'],
  body: String.raw`
<h2 id="why">Why a collation is not just another column property</h2>

<p>A collation decides how every comparison against a column behaves &mdash; whether
<code>'Ada'</code> equals <code>'ada'</code>, how a sort orders accented letters, whether a
unique index rejects a near-duplicate. It is the one column property that changes the
meaning of queries you have already written.</p>

<p>It is also the property whose spellings do not correspond across engines. MySQL has
<code>utf8mb4_0900_ai_ci</code>; MariaDB does not, and has
<code>utf8mb4_general_ci</code> instead; SQLite has three built-ins total, of which
<code>NOCASE</code> folds ASCII only. There is no mapping between them that is correct in
general, and inventing one would mean Schemata quietly deciding that your Turkish
dotless <em>&#305;</em> sorts somewhere you did not ask for.</p>

<div class="note">
  <span class="note-title">Schemata ships no collation mappings at all</span>
  <p>The model names the <em>intent</em> and says separately what each engine calls it. That
  is the only arrangement where nothing is guessed.</p>
</div>

<h2 id="declaring">Declaring an alias</h2>

<div class="api">
  <div class="api-sig">Model&amp; Model::collation(std::string_view alias,
                         Dialect dialect,
                         std::string_view name);

const Collations&amp; Model::collations() const noexcept;</div>
  <div class="api-body">
    <p>Declare what one engine calls a collation this model refers to by name. Chainable, so
    the three dialects read as one block.</p>
    <p><code>name</code> must be a bare word of letters, digits and underscores. A collation
    reaches the server as syntax rather than as a bound parameter, and no quoting form is
    portable across these families, so the restriction is structural &mdash; see
    <a href="#/collations/injection">below</a>.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">void</span> declare_collations(schemata::Model&amp; m) {
    <span class="tok-comment">// Case-insensitive comparison for human-facing names.</span>
    m.collation(<span class="tok-str">"ci"</span>, schemata::Dialect::mysql,   <span class="tok-str">"utf8mb4_0900_ai_ci"</span>)
     .collation(<span class="tok-str">"ci"</span>, schemata::Dialect::mariadb, <span class="tok-str">"utf8mb4_general_ci"</span>)
     .collation(<span class="tok-str">"ci"</span>, schemata::Dialect::sqlite,  <span class="tok-str">"NOCASE"</span>);

    <span class="tok-comment">// Byte-exact comparison for hashes, tokens and JSON.</span>
    m.collation(<span class="tok-str">"bin"</span>, schemata::Dialect::mysql,   <span class="tok-str">"utf8mb4_bin"</span>)
     .collation(<span class="tok-str">"bin"</span>, schemata::Dialect::mariadb, <span class="tok-str">"utf8mb4_bin"</span>)
     .collation(<span class="tok-str">"bin"</span>, schemata::Dialect::sqlite,  <span class="tok-str">"BINARY"</span>);
}</code></pre>

<h2 id="wearing">Wearing one on a column</h2>

<div class="api">
  <div class="api-sig">ColumnBuilder&amp; ColumnBuilder::collation(std::string alias);</div>
  <div class="api-body">
    <p>Compare and sort this column under the named collation. Text columns only &mdash; the
    MySQL family reports no collation at all for a number or a blob, so a model that asked
    for one on those could never match what it read back.
    <a href="#/validation"><code>validate()</code></a> refuses it.</p>
  </div>
</div>

<pre><code data-lang="cpp">SCH_PROP(e, account_name).max_length(64).collation("ci");
SCH_PROP(e, token_hash).max_length(64).fixed_length().collation("bin");</code></pre>

<h2 id="silence">Saying nothing is not the same as asking for the default</h2>

<p>This is the distinction the whole design turns on.</p>

<div class="table-wrap">
<table>
<thead><tr><th>The model</th><th>What the differ does</th></tr></thead>
<tbody>
<tr><td>declares <code>.collation("ci")</code></td>
    <td>Resolves <code>ci</code> for the dialect in hand, compares it against what the
        database reports, and emits <code>COLLATE &lt;name&gt;</code> on every statement
        that touches the column.</td></tr>
<tr><td>says nothing</td>
    <td><strong>Compares nothing</strong>, and carries the database's own value forward into
        any statement that rewrites the column.</td></tr>
</tbody>
</table>
</div>

<div class="danger-note">
  <span class="note-title">What that second row is protecting you from</span>
  <p>MySQL's <code>MODIFY COLUMN</code> <strong>silently resets a column to the table
  default</strong>. It does not preserve the collation; it does not warn. SQLite's table
  rebuild regenerates the whole table from the model, so a collation the model never knew
  about simply ceases to exist.</p>
  <p>A differ that emitted the column as the model describes it would destroy a collation a
  DBA set by hand three years ago, on a change that had nothing to do with it. Carrying the
  live value forward on all four rewrite paths is what stops that.</p>
</div>

<pre><code data-lang="cpp"><span class="tok-comment">// The database has:  name VARCHAR(64) COLLATE utf8mb4_bin
// The model says:    SCH_PROP(e, name).max_length(128);   -- nothing about collation
//
// Schemata emits:    MODIFY COLUMN &#96;name&#96; VARCHAR(128) COLLATE utf8mb4_bin NOT NULL
//                                                            ^^^^^^^^^^^^^^^^^^^
//                    carried forward, because the model never spoke for it.</span></code></pre>

<h2 id="severity">Changing a declared collation is destructive</h2>

<p>Recollating a column reorders every index on it and changes which values a unique
constraint considers equal. Two rows that coexisted under
<code>utf8mb4_bin</code> may be duplicates under <code>utf8mb4_0900_ai_ci</code>, and the
statement fails &mdash; or, worse, succeeds and changes what your queries mean.</p>

<p>So a collation change is classified <strong>destructive</strong>, which means
<code>ensure_schema</code> refuses it unless you opt in explicitly. See
<a href="#/ensure">Ensuring the schema</a>.</p>

<h2 id="scaffold">What the scaffolder emits</h2>

<p>Scaffolding a live database emits <code>.collation(&hellip;)</code> only where a column
<strong>deviates from its table default</strong>, and generates the alias block for you with
the source dialect filled in and the other two commented out.</p>

<div class="note">
  <span class="note-title">Why deviations only</span>
  <p>Measured against a real MariaDB schema: of 279 text columns across 114 tables,
  <strong>7 deviate</strong> from their table default. Emitting all 279 would bury the 7 that
  carry intent under 272 that are just repeating what the table already said. The 7 were six
  JSON and audit columns pinned to <code>utf8mb4_bin</code>, and one primary key pinned to a
  case-insensitive collation &mdash; every one of them a deliberate decision worth carrying
  into the model.</p>
</div>

<pre><code data-lang="cpp"><span class="tok-comment">// Generated by the scaffolder:</span>
<span class="tok-key">inline</span> schemata::Model make_shop_model() {
    schemata::Model m;

    m.collation(<span class="tok-str">"utf8mb4_bin"</span>, schemata::Dialect::mariadb, <span class="tok-str">"utf8mb4_bin"</span>);
    <span class="tok-comment">// m.collation("utf8mb4_bin", schemata::Dialect::mysql,  "...");
    // m.collation("utf8mb4_bin", schemata::Dialect::sqlite, "...");</span>

    m.add&lt;Order&gt;();
    <span class="tok-key">return</span> m;
}</code></pre>

<h2 id="injection">The bare-word rule</h2>

<div class="api">
  <div class="api-sig">std::optional&lt;std::string&gt; collation_problem(std::string_view name);</div>
  <div class="api-body">
    <p>Refuses anything outside <code>[A-Za-z0-9_]</code>. Declared in
    <code>&lt;schemata/core/identifier.h&gt;</code> beside
    <code>identifier_problem()</code>.</p>
    <p>A collation name is the second injection surface after identifiers: it reaches the
    server as syntax, and the usual answer &mdash; quote it &mdash; is not available, because
    the three engines do not agree on a quoting form for one. So the surface is closed
    structurally instead. The check runs when the alias is declared <em>and again</em> in the
    emitter, because the second call can be reached with a name that came off a live server
    rather than out of your source.</p>
  </div>
</div>

<h2 id="known">What is not carried</h2>

<div class="warn">
  <span class="note-title">An index's own collation is lost on a SQLite rebuild</span>
  <p>SQLite lets an index declare a collation of its own, separate from the column's, and
  reports it through no pragma at all &mdash; it exists only in the index's
  <code>CREATE</code> text. A table rebuild regenerates the index from the model and drops
  it. The same applies to a partial index's <code>WHERE</code> clause.</p>
  <p>This is pre-existing and recorded as a known divergence in <code>DESIGN.md</code>. If
  you rely on either, do not let Schemata rebuild that table &mdash; use a
  <a href="#/migrations">migration</a> and write the index yourself.</p>
</div>

<h2 id="sqlite-notes">SQLite specifics worth knowing</h2>

<ul>
  <li><code>NOCASE</code> folds <strong>ASCII only</strong>. <code>'Ä'</code> and
      <code>'ä'</code> are different values under it. If your data is not ASCII, a
      <code>ci</code> alias mapped to <code>NOCASE</code> does not mean on SQLite what it
      means on MySQL, and no library can make it.</li>
  <li>The built-ins are <code>BINARY</code> (the default), <code>NOCASE</code> and
      <code>RTRIM</code>. Anything else must be registered on the connection before the
      statement runs.</li>
  <li>A column's collation lives only in the stored <code>CREATE TABLE</code> text, so
      Schemata reads it by scanning that text. <code>BINARY</code> reads back as "no
      collation", since it is what you get by saying nothing.</li>
</ul>

<h2 id="folding">How comparison folds</h2>

<p>Both sides go through the same normalisation before being compared, so the differ never
reports drift for a difference the engine cannot express:</p>

<div class="table-wrap">
<table>
<thead><tr><th>Fold</th><th>Applies to</th><th>Because</th></tr></thead>
<tbody>
<tr><td>case</td><td>every engine</td><td><code>NOCASE</code> and <code>nocase</code> are the same collation.</td></tr>
<tr><td><code>BINARY</code> &rarr; nothing</td><td>SQLite</td><td>It is the default, so declaring it and saying nothing are the same column.</td></tr>
<tr><td>skipped entirely</td><td>non-text columns</td><td>There is nothing there to compare.</td></tr>
</tbody>
</table>
</div>
`
});

/* ===================================================================== */

window.SCHEMATA_DOCS.push({
  id: 'validation',
  category: 'Types and values',
  title: 'validate()',
  summary: 'Every rule the model checks before a statement is built, grouped by what it protects you from.',
  keywords: ['validate', 'validation', 'problems', 'identity', 'primary key', 'InnoDB',
             'key length', 'index name', 'ENUM', 'one_of', 'SET DEFAULT', 'SET NULL',
             'composite key', 'AUTOINCREMENT', 'diagnostics'],
  body: String.raw`
<h2 id="call">Model::validate()</h2>

<div class="api">
  <div class="api-sig">[[nodiscard]] std::vector&lt;std::string&gt; Model::validate(Dialect dialect) const;</div>
  <div class="api-body">
    <p>Checks the model for problems that would otherwise surface as a failed statement, a
    silently substituted schema object, or drift that never converges. Returns one message
    per problem; an empty vector means the model is sound <em>for that dialect</em>.</p>
    <p>It takes a dialect because several rules only exist on one family. Validate against
    every dialect you intend to support &mdash; a model that is fine on MySQL can be
    impossible on SQLite and the other way round.</p>
  </div>
</div>

<pre><code data-lang="cpp"><span class="tok-key">for</span> (<span class="tok-key">auto</span> d : {schemata::Dialect::sqlite,
               schemata::Dialect::mysql,
               schemata::Dialect::mariadb}) {
    <span class="tok-key">for</span> (<span class="tok-key">const</span> <span class="tok-key">auto</span>&amp; problem : model.validate(d)) {
        std::println(<span class="tok-str">"{}: {}"</span>, schemata::to_string(d), problem);
    }
}</code></pre>

<div class="tip">
  <span class="note-title">Run it in a test, not at startup</span>
  <p>A model is built from source, so its problems are compile-time facts wearing a runtime
  disguise. The right place to catch them is a unit test that asserts the vector is empty
  for each dialect you ship.</p>
</div>

<h2 id="messages">The messages say what to do</h2>

<p>Every message names the table and column, says what is wrong, and where the rule is not
self-evident, says how to fix it. They are meant to be read by whoever wrote the
<code>describe()</code>, not grepped by a tool.</p>

<pre><code data-lang="text">users.id is an identity column but not part of the primary key

orders.total asks for a decimal of 20 digits; a double carries 15 exactly and the
value travels through one, so the digits beyond that would not come back. Narrow the
column, or hold the value as text and do the arithmetic yourself

index 'idx_ts' on 'shipments' shares its name with another index; SQLite keeps index
names unique across the whole database, where the MySQL family keeps them unique only
within a table. Rename it to something like 'shipments_idx_ts' if this model has to
run on SQLite too</code></pre>

<h2 id="rules-identifiers">Identifiers and duplicates</h2>

<ul>
  <li>Every table, column, index and foreign key name is put through
      <code>identifier_problem()</code> for the dialect.</li>
  <li>A table mapped more than once, or a column declared twice on one table.</li>
  <li>A table with no columns.</li>
  <li>The <em>implied</em> index name behind a <code>unique()</code> column is checked too
      &mdash; it is generated at emit time and would otherwise never pass through a check.</li>
</ul>

<h2 id="rules-keys">Keys and identity</h2>

<ul>
  <li><strong>A table with no primary key.</strong> Rows could not be updated or deleted by
      identity, so the tracker would have nothing to work with.</li>
  <li><strong>An identity column that is not part of the primary key</strong>, or whose type
      is not an integer.</li>
  <li><strong>More than one identity column.</strong> Both engines allow at most one.</li>
  <li><strong>A key column declared nullable.</strong> Both engines force a key column to
      <code>NOT NULL</code> whatever the DDL asked for, so the model and the live schema could
      never agree and <em>every run would report drift</em>. The fix is in the entity: drop
      the <code>std::optional</code>.</li>
  <li><strong>SQLite only:</strong> an identity column inside a composite primary key.
      SQLite spells a generated key as <code>INTEGER PRIMARY KEY AUTOINCREMENT</code> on the
      column itself, which only exists for a single-column key. With a composite key the
      keyword is dropped, the column reads back as not generated, and the resulting diff asks
      for a rebuild SQLite cannot do.</li>
</ul>

<h2 id="rules-sizing">Lengths, decimals and precision</h2>

<ul>
  <li><code>max_length</code> must be positive, and applies only to text and blob columns.</li>
  <li><code>fixed_length()</code> with no <code>max_length</code> &mdash; there is no length
      to pad to.</li>
  <li><code>fixed_length()</code> longer than <strong>255</strong>, the most a
      <code>CHAR</code> or <code>BINARY</code> column can be on MySQL and MariaDB, whatever a
      varying column of the same type could hold. Silently dropping the padding would be a
      column that is not what it says; drop <code>fixed_length()</code> to ask for a varying
      column of that length.</li>
  <li>A decimal needs at least one digit of precision, a non-negative scale, and a scale no
      greater than its precision.</li>
  <li>A decimal wider than <strong>15 digits</strong>. The value travels through a
      <code>double</code>, which stops being reversible past that, so a wider column would
      mean writing a number the library cannot read back.</li>
  <li>A <code>scale</code> on anything but a decimal; a <code>precision</code> on anything
      but a decimal or a timestamp.</li>
  <li>A timestamp precision outside 0&ndash;6.</li>
</ul>

<h2 id="rules-enum">Enumerations</h2>

<ul>
  <li><code>one_of()</code> on a column that is not text.</li>
  <li><strong>A repeated value.</strong> MySQL numbers an enumeration by position, so the
      same string listed twice is two different stored values that read back the same.</li>
  <li><strong>A value containing a quote or a backslash.</strong> The engines do not agree
      about escaping &mdash; MySQL treats a backslash as an escape character by default and
      SQLite does not &mdash; so the same literal would make the column accept different
      values on each. Refusing it here is what lets the emitter stay free of escaping
      logic.</li>
</ul>

<h2 id="rules-index">Index key lengths <span class="pill pill-header">MySQL family</span></h2>

<p>Worth catching in the model rather than at migration time, because the two servers fail
differently and <strong>only one of them fails loudly</strong>. MySQL refuses outright.
MariaDB accepts the statement and quietly substitutes something else &mdash; a hash index for
a unique one, a 768-byte prefix for the rest. Neither substitution is what the model asked
for, and neither shows up as drift afterwards, since an index type and a prefix length are
not part of the snapshot.</p>

<ul>
  <li>An index &mdash; including the primary key and any implied unique index &mdash; that
      covers a blob or unbounded text column with no declared length.</li>
  <li>An index whose entry exceeds InnoDB's <strong>3072-byte</strong> limit, counted at four
      bytes a character.</li>
</ul>

<h2 id="rules-defaults">Defaults</h2>

<ul>
  <li><strong>MySQL only:</strong> a default on a column that renders as <code>TEXT</code> or
      <code>BLOB</code>. Not at any version. The manual allows one only "written as an
      expression", and the parenthesised form is unusable here: MySQL records the client
      connection's character set into it, so <code>information_schema</code> reports it back
      as <code>_cp850'x'</code> or <code>_utf8mb4'x'</code> depending on how the connection
      was made &mdash; and the differ would then propose the same change on every run,
      forever.
      <br>The fix is in the message: give the column a <code>max_length</code> so it renders
      as <code>VARCHAR(n)</code>, or drop the default and set the value on insert.</li>
  <li><code>DEFAULT NULL</code> is excused, because it stores no value. So is an
      enumeration, which renders as <code>ENUM(&hellip;)</code> rather than
      <code>TEXT</code>.</li>
  <li>MariaDB stores and returns a plain literal from 10.2.1, which
      <code>ensure_schema</code> checks against the live server &mdash; this rule covers only
      what is impossible regardless of version.</li>
</ul>

<h2 id="rules-fk">Foreign keys</h2>

<ul>
  <li>A foreign key whose target entity is not registered in the model.</li>
  <li>A column count that does not match the referenced table's primary key, or a referenced
      table with no primary key at all.</li>
  <li><strong>MySQL family:</strong> <code>SET DEFAULT</code>. InnoDB parses it and then
      rejects it, so the <code>CREATE TABLE</code> fails outright. It is legal on SQLite.</li>
  <li><strong><code>SET NULL</code> against a non-nullable column.</strong> That fails at
      write time rather than at migration time, which is exactly the kind of delay worth
      collapsing. Declare the member as <code>std::optional</code>.</li>
</ul>

<h2 id="rules-index-names">Index names <span class="pill pill-header">SQLite</span></h2>

<p>Index names are per-database on SQLite and per-table on the MySQL family, so
<code>idx_ts</code> on four tables is ordinary in a MySQL schema and impossible in a SQLite
one. The rule only fires for SQLite.</p>

<div class="note">
  <span class="note-title">Why not refuse it everywhere</span>
  <p>Because a model scaffolded from a real MySQL database could then not be applied back to
  the database it came from. That is too high a price for a portability warning.</p>
</div>

<h2 id="rules-nav">Navigations</h2>

<p>Navigations reach no schema, so nothing here can cause drift &mdash; but every one of
these mistakes would otherwise wait until someone called <code>include()</code> and then
throw from inside a query.</p>

<ul>
  <li>A foreign key behind a navigation that is not mapped as a column.</li>
  <li>A navigation matching against a table whose primary key is not a single column;
      <code>include()</code> can only follow one.</li>
  <li>A navigation whose target entity is simply not registered is <strong>not</strong> a
      problem. A model that maps only one side of a relationship is a perfectly ordinary
      narrow model, and the missing entity costs nothing until something calls
      <code>include()</code>, which says so there.</li>
</ul>

<h2 id="rules-collation">Collations</h2>

<ul>
  <li><code>collation()</code> on a column that is not text.</li>
  <li>An alias with no mapping for the dialect being validated. Reported
      <strong>once per alias</strong>, naming one column that asked for it and how many did
      &mdash; one alias can be worn by hundreds of columns and the fix is a single line, so a
      message per column would bury it.</li>
</ul>
`
});
