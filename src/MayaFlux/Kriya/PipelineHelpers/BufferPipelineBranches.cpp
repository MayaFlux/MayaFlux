#include "MayaFlux/Kriya/BufferPipeline.hpp"

namespace MayaFlux::Kriya {

BufferPipeline& BufferPipeline::branch_if(
    std::function<bool(uint32_t)> condition,
    const std::function<void(BufferPipeline&)>& branch_builder,
    bool synchronous,
    uint64_t samples_per_operation)
{
    auto branch_pipeline = std::make_shared<BufferPipeline>();
    if (m_scheduler) {
        branch_pipeline->m_scheduler = m_scheduler;
    }
    branch_pipeline->m_buffer_manager = m_buffer_manager;
    branch_pipeline->m_io_manager = m_io_manager;
    branch_builder(*branch_pipeline);

    m_branches.push_back({ .condition = std::move(condition),
        .pipeline = std::move(branch_pipeline),
        .synchronous = synchronous,
        .samples_per_operation = samples_per_operation });

    return *this;
}

std::shared_ptr<Vruta::SoundRoutine> BufferPipeline::dispatch_branch_async(BranchInfo& branch, uint64_t)
{
    if (!m_scheduler)
        return nullptr;

    branch.pipeline->begin_run(true);

    auto branch_routine = branch.pipeline->execute_internal(1, branch.samples_per_operation);

    auto task = std::make_shared<Vruta::SoundRoutine>(std::move(branch_routine));
    branch.pipeline->launch(task);

    m_branch_tasks.push_back(task);

    return task;
}

std::shared_ptr<Vruta::GraphicsRoutine> BufferPipeline::dispatch_frame_branch(BranchInfo& branch)
{
    if (!m_scheduler)
        return nullptr;

    branch.pipeline->begin_run(true);

    auto task = std::make_shared<Vruta::GraphicsRoutine>(
        branch.pipeline->execute_frame_internal(1, branch.samples_per_operation));
    branch.pipeline->launch(task);

    m_branch_tasks.push_back(task);

    return task;
}

void BufferPipeline::cleanup_completed_branches()
{
    std::erase_if(m_branch_tasks, [](const auto& task) {
        return !task || !task->is_active();
    });
}

}
