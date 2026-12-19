/* SPDX-License-Identifier: GPL-3.0-or-later
 * Minimal stand-in for GNU Radio's block API: just enough to compile gr-ale's lib/decode_ff_impl.cc unchanged outside GNU Radio
 * (open705 reference harness, tools/ref/ale; never part of a firmware build). */
#ifndef O705_STUB_GR_BLOCK_H
#define O705_STUB_GR_BLOCK_H
#include <memory>
#include <vector>
#include <gnuradio/attributes.h>
#include <gnuradio/io_signature.h>
namespace boost { using std::shared_ptr; }
typedef std::vector<int> gr_vector_int;
typedef std::vector<const void *> gr_vector_const_void_star;
typedef std::vector<void *> gr_vector_void_star;
namespace gr {
struct block {
    block() {}
    block(const char *, int, int) {}
    virtual ~block() {}
    void consume_each(int) {}
};
}
namespace gnuradio { template <class T> std::shared_ptr<T> get_initial_sptr(T *p) { return std::shared_ptr<T>(p); } }
#endif
