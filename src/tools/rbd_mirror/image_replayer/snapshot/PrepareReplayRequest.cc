// -*- mode:C++; tab-width:8; c-basic-offset:2; indent-tabs-mode:nil -*-
// vim: ts=8 sw=2 sts=2 expandtab

#include "PrepareReplayRequest.h"
#include "common/debug.h"
#include "common/dout.h"
#include "common/errno.h"
#include "cls/rbd/cls_rbd_types.h"
#include "librbd/ImageCtx.h"
#include "librbd/Types.h"
#include <shared_mutex>
#include "librbd/Utils.h"
#include "librbd/mirror/snapshot/ImageMeta.h"
#include "tools/rbd_mirror/ProgressContext.h"
#include "tools/rbd_mirror/image_replayer/snapshot/StateBuilder.h"

#define dout_context g_ceph_context
#define dout_subsys ceph_subsys_rbd_mirror
#undef dout_prefix
#define dout_prefix *_dout << "rbd::mirror::image_replayer::snapshot::" \
                           << "PrepareReplayRequest: " << this << " " \
                           << __func__ << ": "

namespace rbd {
namespace mirror {
namespace image_replayer {
namespace snapshot {

using librbd::util::create_context_callback;

template <typename I>
void PrepareReplayRequest<I>::send() {
  *m_resync_requested = false;
  *m_syncing = false;

  load_local_image_meta();
}

template <typename I>
void PrepareReplayRequest<I>::load_local_image_meta() {
  dout(15) << dendl;

  ceph_assert(m_state_builder->local_image_meta == nullptr);
  m_state_builder->local_image_meta =
    librbd::mirror::snapshot::ImageMeta<I>::create(
      m_state_builder->local_image_ctx, m_local_mirror_uuid);

  auto ctx = create_context_callback<
    PrepareReplayRequest<I>,
    &PrepareReplayRequest<I>::handle_load_local_image_meta>(this);
  m_state_builder->local_image_meta->load(ctx);
}

template <typename I>
void PrepareReplayRequest<I>::handle_load_local_image_meta(int r) {
  dout(15) << "r=" << r << dendl;

  if (r < 0 && r != -ENOENT) {
    derr << "failed to load local image-meta: " << cpp_strerror(r) << dendl;
    finish(r);
    return;
  }

  if (r >= 0 && m_state_builder->local_image_meta->resync_requested &&
      m_state_builder->is_remote_primary()) {
    // an explicit resync is processed before the compatibility guard so
    // a rejected destination can always recover
    *m_resync_requested = true;
    finish(0);
    return;
  }

  r = check_folded_destination();
  if (r < 0) {
    finish(r);
    return;
  }
  finish(0);
}

template <typename I>
int PrepareReplayRequest<I>::check_folded_destination() {
  const uint32_t remote_flags = m_state_builder->remote_mirror_flags;
  if ((remote_flags & cls::rbd::MIRROR_IMAGE_FLAG_FLATTEN) == 0) {
    return 0;
  }

  const uint32_t local_flags = m_state_builder->local_mirror_flags;
  if ((local_flags & cls::rbd::MIRROR_IMAGE_FLAG_FLATTEN) == 0) {
    m_state_builder->replay_error_description =
      "flattened snapshot mirroring requires a parentless destination. "
      "Run rbd mirror image resync on the non-primary image to recreate "
      "it.";
    derr << m_state_builder->replay_error_description << dendl;
    return -EINVAL;
  }

  auto local_image_ctx = m_state_builder->local_image_ctx;
  std::shared_lock image_locker{local_image_ctx->image_lock};
  bool has_parent = local_image_ctx->parent_md.spec.exists();
  if (!has_parent) {
    for (auto &snap_info_pair : local_image_ctx->snap_info) {
      if (snap_info_pair.second.parent.spec.exists()) {
        has_parent = true;
        break;
      }
    }
  }
  image_locker.unlock();

  if (has_parent) {
    m_state_builder->replay_error_description =
      "flattened snapshot mirroring requires a parentless destination, "
      "but the destination image or one of its snapshots retains a "
      "parent. Run rbd mirror image resync on the non-primary image to "
      "recreate it.";
    derr << m_state_builder->replay_error_description << dendl;
    return -EINVAL;
  }

  return 0;
}

} // namespace snapshot
} // namespace image_replayer
} // namespace mirror
} // namespace rbd

template class rbd::mirror::image_replayer::snapshot::PrepareReplayRequest<librbd::ImageCtx>;
