// No VA-API in this build: a screen's pictures come in shared memory.

#include "linux/dma_buf.h"

namespace ratcast::dmabuf {

Result<std::shared_ptr<Importer>> open_importer() { return fail(Errc::Unavailable); }

}  // namespace ratcast::dmabuf
