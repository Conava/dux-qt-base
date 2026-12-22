#pragma once

#include <qbytearrayview.h>
#include <qlist.h>
#include <qtypes.h>

namespace qs::core {

struct PageRange {
	quintptr start = 0;
	quintptr end = 0;
};

// Read-only startup file mappings in smaps text that hold no anonymous or swapped pages.
QList<PageRange> cleanMappings(QByteArrayView smaps);

// Unmaps clean pages of loaded objects, which the page cache maps back on the next access.
void dropStartupPages();

} // namespace qs::core
