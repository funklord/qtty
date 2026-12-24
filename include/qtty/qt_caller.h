// qtty/qt_caller.h -- Qt's own definition of a function that a header here
// defines in its place, and whether it was Qt that called.
//
// For those headers, qtty/qapplication_state.h and qtty/qscreen_geometry.h; it
// defines nothing of Qt's and is of no use by itself.
#pragma once
#include <QtGlobal>
#include <dlfcn.h>
#include <link.h>

namespace Qtty {
namespace state_detail {

template <typename Function>
Function *qt(const char *name) {
	return reinterpret_cast<Function *>(dlsym(RTLD_NEXT, name));
}

// Where a library's code is, found once. Not dladdr() for each call:
// that reads a library's whole symbol table, and Qt asks hasFocus() of every
// widget it lays out.
struct Code {
	quintptr inside = 0, from = 0, to = 0;
	bool has(const void *at) const {
		return quintptr(at) >= from && quintptr(at) < to;
	}
};

inline int find_code(dl_phdr_info *object, size_t, void *into) {
	Code *const c = static_cast<Code *>(into);
	for (int i = 0; i < object->dlpi_phnum; ++i) {
		const auto &part = object->dlpi_phdr[i];
		const quintptr start = object->dlpi_addr + part.p_vaddr;
		if (part.p_type != PT_LOAD || c->inside < start
		    || c->inside - start >= part.p_memsz) continue;
		c->from = start;
		c->to = start + part.p_memsz;
		return 1;
	}
	return 0;
}

// The library that has this symbol; no code at all where none has.
inline Code code_of(const char *symbol) {
	Code c;
	c.inside = quintptr(dlsym(RTLD_NEXT, symbol));
	if (c.inside) dl_iterate_phdr(find_code, &c);
	return c;
}

} // namespace state_detail
} // namespace Qtty
