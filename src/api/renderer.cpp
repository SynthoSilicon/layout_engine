// Renderer (views.hpp), and the parts of the session handle that
// need ViewRenderPipeline complete. They are apart from views.cpp
// because the pipeline's headers are slow to compile.

#include "views.hpp"
#include "api_internal.hpp"
#include "edit_ops.hpp"
#include "le_handle.hpp"
#include "lock_check.hpp"
#include "../pipelines/view_render_pipeline.hpp"

#include <memory>
#include <mutex>
#include <shared_mutex>
#include <utility>

LeHandle::LeHandle() : view_render_pipeline(std::make_unique<le::ViewRenderPipeline>()) {}

LeHandle::~LeHandle() = default;

void LeHandle::apply_max_concurrency(int32_t threads)
{
    max_concurrency_ = threads;
    // No setter on global_control itself - destroy the old limit
    // before constructing the new one (a live global_control's own
    // limit is the min across every currently-constructed instance,
    // so leaving the old one alive while constructing a new one could
    // never raise the effective limit, only lower it).
    concurrency_control_.reset();
    concurrency_control_.emplace(oneapi::tbb::global_control::max_allowed_parallelism, static_cast<size_t>(threads));
    // Blend2D's render threads are its own, outside TBB's arena.
    view_render_pipeline->set_render_thread_count(static_cast<uint32_t>(threads));
}

namespace le
{
    namespace
    {
        // Tracy pairs a FrameMarkStart with its FrameMarkEnd by the name's
        // pointer, so both must pass this one constant.
        constexpr const char *kRenderFrameName = "render";
    }

    void Renderer::wait_until_needed() const { handle_->wait_for_render_needed(); }

    void Renderer::cancel_wait() const { handle_->cancel_render_wait(); }

    bool Renderer::is_rendering() const { return handle_->is_rendering_.load(std::memory_order_relaxed); }

    bool Renderer::renders_held() const { return handle_->renders_held(); }

    RenderedFrame Renderer::render() const
    {
        // The GUI render thread and the Tcl thread (dump_png) both render;
        // render_mutex_ keeps their pipeline runs apart. mutex_ is only
        // shared, so panel reads stay live during a render: the render
        // mutates nothing but view_render_pipeline (and the flightline
        // cache, which has its own mutex).
        const lock_check::Scope check(handle_, "a render");
        std::lock_guard<std::mutex> render_lock(handle_->render_mutex_);
        std::shared_lock<std::shared_mutex> lock(handle_->mutex_);

        // An unsized viewport has nothing to render, and Blend2D can't
        // make a zero-sized image.
        if (handle_->viewport_width_px() <= 0 || handle_->viewport_height_px() <= 0)
            return {};

        // Named start/end marks: frames happen on demand, not once per
        // vsync, so each gets its own duration in Tracy's timeline.
        FrameMarkStart(kRenderFrameName);
        const ViewRenderOptions options = api_detail::view_render_options_for(handle_);

        // is_rendering_ covers only a real recompute, so a poller's
        // spinner doesn't flicker for no-op calls.
        const bool will_recompute = handle_->view_render_pipeline->would_recompute(options);
        if (will_recompute)
            handle_->is_rendering_.store(true, std::memory_order_relaxed);
        struct RenderingGuard
        {
            LeHandle *handle;
            bool active;
            ~RenderingGuard()
            {
                if (active)
                    handle->is_rendering_.store(false, std::memory_order_relaxed);
            }
        } rendering_guard{handle_, will_recompute};

        ViewRenderPipeline::WarmOutput output = handle_->view_render_pipeline->run(&handle_->root, options);
        FrameMarkEnd(kRenderFrameName);

        if (!output.frame || output.frame->empty)
            return {};
        // Frames are immutable, so sharing ownership of this one keeps
        // `data` valid however many renders follow.
        const auto &buffer = output.frame->buffer;
        return RenderedFrame{
            .data = buffer.data,
            .width = buffer.width,
            .height = buffer.height,
            .row_bytes = buffer.row_bytes,
            .pixels = std::move(output.frame),
            .view = edit::view_state(*handle_),
        };
    }
}
