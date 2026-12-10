// No VA-API in this build: no picture lies in DMA-BUFs the engine hands out.

#include "ratcast/engine/dma_buf.h"

namespace ratcast {

Result<DmaBufPicture> export_dma_buf(const VideoFrame&) { return fail(Errc::Unavailable); }

}  // namespace ratcast
