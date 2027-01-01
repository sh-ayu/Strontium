"""Use the SDK declarations without instantiating the launcher's process-wide logger."""
import re
import sys
from pathlib import Path

sdk = Path(sys.argv[1]) / "include/pl"
out = Path(sys.argv[2])
mod = (sdk / "Mod.hpp").read_text(encoding="utf-8")
logger = (sdk / "Logger.hpp").read_text(encoding="utf-8")
logger, count = re.subn(r'^inline auto &preloaderLogger = [^;]+;$', '', logger, flags=re.MULTILINE)
# Do not instantiate the SDK's inline process-level containers in the mod.
logger, statics = re.subn(r'inline static ([^;{}]+?sLogger(?:s|Mutex))\{\};', r'static \1;', logger)
if statics != 2 or count != 1 or mod.count('#include "pl/Logger.hpp"') != 1:
    raise ValueError("Review changed preloader SDK before packaging")
out.parent.mkdir(parents=True, exist_ok=True)
for dest, data in [(out.with_name("StrontiumLogger.hpp"), logger),
                   (out, mod.replace('#include "pl/Logger.hpp"', '#include "StrontiumLogger.hpp"'))]:
    if not dest.exists() or dest.read_text(encoding="utf-8") != data:
        dest.write_text(data, encoding="utf-8", newline="\n")
