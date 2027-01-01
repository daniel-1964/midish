#!/bin/sh -eu
#
# Generate HTML versions of the mdoc man pages for Windows users who
# don't have a man/mandoc/groff installation. Requires groff with grohtml.
#
if ! command -v groff >/dev/null 2>&1; then
    echo "gen-manhtml.sh: groff (with grohtml) is required" >&2
    exit 1
fi

nav='<p><a href="manual.html">User'\''s manual</a> | <a href="midish.html">midish(1)</a> | <a href="smfplay.html">smfplay(1)</a> | <a href="smfrec.html">smfrec(1)</a></p>'

for page in midish smfplay smfrec; do
    groff -mdoc -Thtml "${page}.1" |
    sed \
        -e '/^<!-- CreationDate:/d' \
        -e "s#<title></title>#<title>${page}(1)</title>#" \
        -e 's#<body>#<body>\
'"$nav"'#' \
        -e 's#href="man:midish(1)"#href="midish.html"#g' \
        -e 's#href="man:smfplay(1)"#href="smfplay.html"#g' \
        -e 's#href="man:smfrec(1)"#href="smfrec.html"#g' \
        -e 's#<a href="man:midi(4)"><i>midi</i>(4)</a>#<i>midi</i>(4)#g' \
        -e 's#<a href="man:midiplay(1)"><i>midiplay</i>(1)</a>#<i>midiplay</i>(1)#g' \
        > "${page}.html"
done
