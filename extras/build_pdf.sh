#!/bin/sh
#
# Builds a PDF version of the documentation, at pdf_build/latex/refman.pdf.
#
# Uses the settings in Doxyfile, except that only LaTeX output is generated, and it goes in
# pdf_build/ instead of docs/ (so the HTML documentation is not changed).
#
# Requires doxygen, make and pdflatex (see CONTRIBUTING.md).

set -e

OUTPUT_DIR=pdf_build

# Paths in Doxyfile are relative to the root of the repository
cd "$(dirname "$0")/.."

for cmd in doxygen make pdflatex makeindex; do
    if ! command -v "$cmd" > /dev/null 2>&1; then
        echo "$cmd not found, see 'Building a PDF' in CONTRIBUTING.md" >&2
        exit 1
    fi
done

rm -rf "$OUTPUT_DIR"

# Later settings override earlier ones
{
    cat Doxyfile
    echo "GENERATE_HTML = NO"
    echo "GENERATE_LATEX = YES"
    echo "OUTPUT_DIRECTORY = $OUTPUT_DIR"
} | doxygen -

make -C "$OUTPUT_DIR/latex"

echo "PDF documentation: $OUTPUT_DIR/latex/refman.pdf"
