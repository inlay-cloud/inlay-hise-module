"""Keep script errors fatal in the generated test runner's HISE frontend."""

import re
import sys
from pathlib import Path


def absolute_includes(source, original_dir):
    return re.sub(
        r'(?m)^(#\s*include\s*")([^"\n]+)(")',
        lambda match: match[1] + str((original_dir / match[2]).resolve()) + match[3],
        source,
    )


sdk = Path(sys.argv[1])
generated_code = Path(sys.argv[2])
module = sdk / "hi_scripting"
translation_unit = module / "hi_scripting_01.cpp"
source = translation_unit.read_text()

# These are the frontend branches that HISE normally logs and discards.
error_handlers = (
    (
        "scripting/engine/HiseJavascriptEngine.cpp",
        "ignoreUnused(message);\n\tDBG(getErrorMessage(message));",
        "throw Error::fromLocation(*this, message);",
    ),
    (
        "scripting/engine/JavascriptEngineAdditionalMethods.cpp",
        "#if JUCE_DEBUG\n\tDBG(errorMessage);\n#else\n\tignoreUnused(errorMessage);\n#endif",
        "throw errorMessage;",
    ),
)

for relative_path, original, replacement in error_handlers:
    original_file = module / relative_path
    implementation = original_file.read_text()
    include = f'#include "{relative_path}"'
    if implementation.count(original) != 1 or source.count(include) != 1:
        sys.exit(f"Could not enable HISE script error handling in {original_file}")

    staged = generated_code / original_file.name
    implementation = implementation.replace(original, replacement)
    staged.write_text(absolute_includes(implementation, original_file.parent))
    source = source.replace(include, f'#include "{staged}"')

(generated_code / "include_hi_scripting_01.cpp").write_text(absolute_includes(source, module))
