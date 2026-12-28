#pragma once

namespace se {

// Which build of the engine this is: its version, the commit it was built from and that commit's
// day, such as "0.2.0 (91658c26, 2026-12-24)". A + after the commit: with changes on top of it.
const char* BuildName();

}  // namespace se
