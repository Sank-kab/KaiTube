// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <memory>
#include <type_traits>
#include <utility>
#include <borealis.hpp>
#include "newpipe/http_client.hpp"
#include "newpipe/log.hpp"
#include "newpipe/ui_text.hpp"
namespace newpipe {
struct UiLifetime {
  std::atomic_bool alive{true};
  std::atomic<unsigned> generation{0};
};
template <class Work, class Done>
void ui_job(std::shared_ptr<UiLifetime> life, Work work, Done done) {
  unsigned generation = ++life->generation;
  brls::async([life, generation, work = std::move(work),
               done = std::move(done)]() mutable {
    struct ThreadHttpCleanup {
      ~ThreadHttpCleanup() { cleanup_thread_http_client(); }
    } http_cleanup_guard;
    HttpCancelScope cancellation(&ui_requests_cancel);
    if (ui_requests_cancel.load() || !life->alive) {
      return;
    }
    using Value = std::invoke_result_t<Work>;
    Value value{};
    std::string error;
    try {
      logf("ui_job: work begin generation=%u", generation);
      value = work();
      logf("ui_job: work end generation=%u", generation);
    } catch (const std::exception &e) {
      error = e.what();
    } catch (...) {
      error = newpipe::ui("Caricamento non riuscito");
    }
    if (ui_requests_cancel.load() || !life->alive) {
      return;
    }
    brls::sync([life, generation, value = std::move(value), error,
                done = std::move(done)]() mutable {
      if (life->alive && !ui_requests_cancel.load() && life->generation == generation)
        { logf("ui_job: apply begin generation=%u",generation); done(std::move(value), error); logf("ui_job: apply end generation=%u",generation); }
    });
  });
}
} // namespace newpipe
