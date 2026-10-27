#pragma once

namespace editor {
// Zero permits startup. Otherwise the caller must immediately return this exit code,
// before constructing application state. Any warning belongs to a local process.
int checkNetworkLaunch();
}
