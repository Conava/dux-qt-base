#include "pagedrop.hpp"
#include <algorithm>
#include <cstddef>
#include <optional>

#include <qbytearrayview.h>
#include <qfile.h>
#include <qlist.h>
#include <qsystemdetection.h>
#include <qtenvironmentvariables.h>
#include <qtypes.h>
#include <span>

#if defined(Q_OS_LINUX) && defined(__GLIBC__)
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace qs::core {

namespace {

struct SmapsEntry {
	PageRange range;
	bool startup = false;
	bool anonymousClean = false;
	bool swapClean = false;

	[[nodiscard]] bool clean() const {
		return this->startup && this->anonymousClean && this->swapClean;
	}
};

QByteArrayView takeField(QByteArrayView& rest) {
	rest = rest.trimmed();
	const auto end = rest.indexOf(' ');
	const auto field = end < 0 ? rest : rest.first(end);
	rest = rest.sliced(field.size());
	return field;
}

// A mapping with anonymous pages holds relocated data that only this process has, and smaps
// counts those under Swap instead of Anonymous once they are swapped out.
bool zeroKb(QByteArrayView value) { return value.trimmed() == "0 kB"; }

// Startup touches far more code than idle does. Files under the runtime directory sit in
// memory either way, so dropping their mappings would free nothing.
bool startupPages(QByteArrayView path) {
	if (!path.startsWith('/') || path.endsWith(" (deleted)")) return false;
	return !path.startsWith("/memfd:") && !path.startsWith("/dev/") && !path.startsWith("/run/");
}

SmapsEntry parseHeader(QByteArrayView range, QByteArrayView rest) {
	const auto perms = takeField(rest);
	for (auto skipped = 0; skipped < 3; ++skipped) takeField(rest);

	const auto dash = range.indexOf('-');
	if (dash < 0) return {};

	auto startOk = false;
	auto endOk = false;
	const auto start = range.first(dash).toULongLong(&startOk, 16);
	const auto end = range.sliced(dash + 1).toULongLong(&endOk, 16);
	if (!startOk || !endOk || start >= end) return {};

	return {
	    .range = {.start = static_cast<quintptr>(start), .end = static_cast<quintptr>(end)},
	    .startup = perms.size() == 4 && perms.at(1) != 'w' && startupPages(rest.trimmed()),
	};
}

#if defined(Q_OS_LINUX) && defined(__GLIBC__)
struct LoaderGeneration {
	quint64 adds = 0;
	quint64 subs = 0;

	[[nodiscard]] bool operator==(const LoaderGeneration& other) const = default;
};

std::optional<LoaderGeneration> generationOf(const dl_phdr_info* info, size_t size) {
	if (size < offsetof(dl_phdr_info, dlpi_subs) + sizeof(info->dlpi_subs)) return std::nullopt;
	return LoaderGeneration {.adds = info->dlpi_adds, .subs = info->dlpi_subs};
}

std::optional<LoaderGeneration> loaderGeneration() {
	auto generation = std::optional<LoaderGeneration>();

	dl_iterate_phdr(
	    [](dl_phdr_info* info, size_t size, void* data) {
		    *static_cast<std::optional<LoaderGeneration>*>(data) = generationOf(info, size);
		    return 1;
	    },
	    &generation
	);

	return generation;
}

struct SegmentDrop {
	LoaderGeneration generation;
	QList<PageRange> mappings;
	quintptr page = 0;
};

int dropSegments(dl_phdr_info* info, size_t size, void* data) {
	const auto* drop = static_cast<const SegmentDrop*>(data);
	if (generationOf(info, size) != drop->generation) return 1;

	for (const auto& segment: std::span(info->dlpi_phdr, info->dlpi_phnum)) {
		if (segment.p_type != PT_LOAD || (segment.p_flags & PF_W) != 0) continue;

		const quintptr address = info->dlpi_addr + segment.p_vaddr;
		const auto first = (address + drop->page - 1) & ~(drop->page - 1);
		const auto last = (address + std::min(segment.p_filesz, segment.p_memsz)) & ~(drop->page - 1);

		for (const auto& mapping: drop->mappings) {
			const auto start = std::max(first, mapping.start);
			const auto end = std::min(last, mapping.end);
			if (start >= end) continue;
			madvise(reinterpret_cast<void*>(start), end - start, MADV_DONTNEED); // NOLINT
		}
	}

	return 0;
}
#endif

} // namespace

QList<PageRange> cleanMappings(QByteArrayView smaps) {
	auto mappings = QList<PageRange>();
	auto entry = SmapsEntry();

	for (qsizetype from = 0; from < smaps.size();) {
		auto to = smaps.indexOf('\n', from);
		if (to < 0) to = smaps.size();
		auto rest = smaps.sliced(from, to - from);
		from = to + 1;

		const auto key = takeField(rest);
		if (key.isEmpty()) continue;

		if (!key.endsWith(':')) {
			if (entry.clean()) mappings.append(entry.range);
			entry = parseHeader(key, rest);
			continue;
		}

		if (key == "Anonymous:") entry.anonymousClean = zeroKb(rest);
		else if (key == "Swap:") entry.swapClean = zeroKb(rest);
	}

	if (entry.clean()) mappings.append(entry.range);
	return mappings;
}

// Font and other file mappings can be unmapped meanwhile and their range reused by the heap.
void dropStartupPages() {
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
	if (qEnvironmentVariableIsSet("QS_NO_PAGE_DROP")) return;

	const auto generation = loaderGeneration();
	if (!generation) return;

	// glibc: dladdr() waits on dl_load_lock for loads still relocating, and dlclose() unmaps
	// under dl_load_write_lock, which dl_iterate_phdr() holds.
	auto info = Dl_info();
	if (!dladdr(reinterpret_cast<void*>(&dropStartupPages), &info)) return;

	const auto page = sysconf(_SC_PAGESIZE);
	if (page <= 0) return;

	auto maps = QFile("/proc/self/smaps");
	if (!maps.open(QFile::ReadOnly)) return;

	auto drop = SegmentDrop {
	    .generation = *generation,
	    .mappings = cleanMappings(maps.readAll()),
	    .page = static_cast<quintptr>(page),
	};

	dl_iterate_phdr(&dropSegments, &drop);
#endif
}

} // namespace qs::core
