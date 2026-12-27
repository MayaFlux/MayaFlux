#include "BufferProcessingChain.hpp"

#include "Buffer.hpp"

#include "MayaFlux/Journal/Archivist.hpp"

namespace MayaFlux::Buffers {

bool BufferProcessingChain::add_processor(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer, std::string* rejection_reason)
{
    if (m_is_processing.load(std::memory_order_acquire) || processor->m_active_processing.load(std::memory_order_acquire) > 0) {
        return queue_pending_processor_op(processor, buffer, true, false, rejection_reason);
    }

    if (m_pending_ops.has_pending()) {
        process_pending_processor_operations();
    }

    return add_processor_direct(processor, buffer, rejection_reason);
}

bool BufferProcessingChain::add_processor_direct(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer, std::string* rejection_reason)
{
    auto processor_token = processor->get_processing_token();

    switch (m_enforcement_strategy) {
    case TokenEnforcementStrategy::STRICT:
        if (processor_token != m_token_filter_mask) {
            if (rejection_reason) {
                *rejection_reason = "Processor token (" + std::to_string(static_cast<uint32_t>(processor_token)) + ") does not exactly match chain's preferred token (" + std::to_string(static_cast<uint32_t>(m_token_filter_mask)) + ") in STRICT mode";
            }
            return false;
        }
        break;

    case TokenEnforcementStrategy::FILTERED:
        if (!are_tokens_compatible(m_token_filter_mask, processor_token)) {
            if (rejection_reason) {
                *rejection_reason = "Processor token (" + std::to_string(static_cast<uint32_t>(processor_token)) + ") is not compatible with chain's preferred token (" + std::to_string(static_cast<uint32_t>(m_token_filter_mask)) + ") in FILTERED mode";
            }
            return false;
        }
        break;

    case TokenEnforcementStrategy::OVERRIDE_SKIP:
    case TokenEnforcementStrategy::OVERRIDE_REJECT:
    case TokenEnforcementStrategy::IGNORE:
        break;
    }

    const bool listed = m_buffer_processors.update([&](ProcessorLists& lists) {
        auto& processors = lists[buffer];
        if (std::ranges::find(processors, processor) != processors.end()) {
            return false;
        }
        processors.push_back(processor);
        return true;
    });

    if (!listed) {
        if (rejection_reason) {
            *rejection_reason = "Processor already exists in chain for this buffer";
        }
        return false;
    }

    processor->on_attach(buffer);

    return true;
}

void BufferProcessingChain::remove_processor(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    remove_processor_internal(processor, buffer, false);
}

void BufferProcessingChain::remove_processor_anywhere(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    remove_processor_internal(processor, buffer, true);
}

void BufferProcessingChain::remove_processor_internal(
    const std::shared_ptr<BufferProcessor>& processor,
    const std::shared_ptr<Buffer>& buffer,
    bool search_all_slots)
{
    if (m_is_processing.load(std::memory_order_acquire)) {
        queue_pending_processor_op(processor, buffer, false, search_all_slots);
        return;
    }

    if (m_pending_ops.has_pending()) {
        process_pending_processor_operations();
    }

    if (search_all_slots) {
        remove_processor_anywhere_direct(processor, buffer);
    } else {
        remove_processor_direct(processor, buffer);
    }
}

void BufferProcessingChain::remove_processor_direct(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    const auto listed = get_processors(buffer);
    if (std::ranges::find(listed, processor) == listed.end()) {
        return;
    }

    processor->on_detach(buffer);
    m_buffer_processors.update([&](ProcessorLists& lists) {
        const auto slot = lists.find(buffer);
        return slot != lists.end() && std::erase(slot->second, processor) > 0;
    });
}

void BufferProcessingChain::remove_processor_anywhere_direct(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    const auto listed = get_processors(buffer);
    if (std::ranges::find(listed, processor) != listed.end()) {
        remove_processor_direct(processor, buffer);
        return;
    }

    const auto remove_slot = [&processor, &buffer](Memory::SnapshotCell<SlotProcessors>& slots) {
        if (Memory::find_in(slots, buffer) != processor) {
            return false;
        }
        processor->on_detach(buffer);
        slots.update([&buffer](SlotProcessors& held) { held.erase(buffer); });
        return true;
    };

    if (remove_slot(m_preprocessors)
        || remove_slot(m_postprocessors)
        || remove_slot(m_final_processors)) {
        return;
    }
}

void BufferProcessingChain::process_non_owning(const std::shared_ptr<Buffer>& buffer)
{
    if (m_pending_ops.has_pending()) {
        process_pending_processor_operations();
    }

    const auto lists = m_buffer_processors.read();
    const auto it = lists->find(buffer);
    if (it == lists->end() || it->second.empty()) {
        return;
    }

    for (const auto& processor : it->second) {
        bool should_process = true;

        if (m_enforcement_strategy == TokenEnforcementStrategy::OVERRIDE_SKIP) {
            auto processor_token = processor->get_processing_token();
            should_process = are_tokens_compatible(m_token_filter_mask, processor_token);
        }

        if (should_process) {
            processor->process_non_owning(buffer);
        }
    }

    if (m_enforcement_strategy == TokenEnforcementStrategy::OVERRIDE_REJECT) {
        cleanup_rejected_processors(buffer);
    }
}

void BufferProcessingChain::process(const std::shared_ptr<Buffer>& buffer)
{
    bool expected = false;
    if (!m_is_processing.compare_exchange_strong(expected, true,
            std::memory_order_acquire, std::memory_order_relaxed)) {
        return;
    }

    if (m_pending_ops.has_pending()) {
        process_pending_processor_operations();
    }

    const auto lists = m_buffer_processors.read();
    const auto it = lists->find(buffer);
    if (it == lists->end() || it->second.empty()) {
        m_is_processing.store(false, std::memory_order_release);
        return;
    }

    for (const auto& processor : it->second) {
        bool should_process = true;

        if (m_enforcement_strategy == TokenEnforcementStrategy::OVERRIDE_SKIP) {
            auto processor_token = processor->get_processing_token();
            should_process = are_tokens_compatible(m_token_filter_mask, processor_token);
        }

        if (should_process) {
            processor->process(buffer);
        }
    }

    if (m_enforcement_strategy == TokenEnforcementStrategy::OVERRIDE_REJECT) {
        cleanup_rejected_processors(buffer);
    }

    m_is_processing.store(false, std::memory_order_release);
}

void BufferProcessingChain::process_complete(const std::shared_ptr<Buffer>& buffer)
{
    preprocess(buffer);
    process(buffer);
    postprocess(buffer);
    process_final(buffer);
}

void BufferProcessingChain::process_pending_processor_operations()
{
    m_pending_ops.drain([this](PendingProcessorOp&& op) {
        if (op.is_addition) {
            add_processor_direct(op.processor, op.buffer);
        } else if (op.search_all_slots) {
            remove_processor_anywhere_direct(op.processor, op.buffer);
        } else {
            remove_processor_direct(op.processor, op.buffer);
        }
    });
}

void BufferProcessingChain::add_preprocessor(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    processor->on_attach(buffer);
    Memory::put_in(m_preprocessors, buffer, processor);
}

void BufferProcessingChain::add_postprocessor(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    processor->on_attach(buffer);
    Memory::put_in(m_postprocessors, buffer, processor);
}

void BufferProcessingChain::add_final_processor(const std::shared_ptr<BufferProcessor>& processor, const std::shared_ptr<Buffer>& buffer)
{
    processor->on_attach(buffer);
    Memory::put_in(m_final_processors, buffer, processor);
}

bool BufferProcessingChain::has_processors(const std::shared_ptr<Buffer>& buffer) const
{
    const auto lists = m_buffer_processors.read();
    const auto it = lists->find(buffer);
    return it != lists->end() && !it->second.empty();
}

std::vector<std::shared_ptr<BufferProcessor>> BufferProcessingChain::get_processors(const std::shared_ptr<Buffer>& buffer) const
{
    return Memory::find_in(m_buffer_processors, buffer).value_or(std::vector<std::shared_ptr<BufferProcessor>> {});
}

std::shared_ptr<BufferProcessor>
BufferProcessingChain::get_preprocessor(const std::shared_ptr<Buffer>& buffer) const
{
    return Memory::find_in(m_preprocessors, buffer).value_or(nullptr);
}

std::shared_ptr<BufferProcessor>
BufferProcessingChain::get_postprocessor(const std::shared_ptr<Buffer>& buffer) const
{
    return Memory::find_in(m_postprocessors, buffer).value_or(nullptr);
}

std::shared_ptr<BufferProcessor>
BufferProcessingChain::get_final_processor(const std::shared_ptr<Buffer>& buffer) const
{
    return Memory::find_in(m_final_processors, buffer).value_or(nullptr);
}

void BufferProcessingChain::preprocess(const std::shared_ptr<Buffer>& buffer)
{
    if (const auto processor = get_preprocessor(buffer)) {
        processor->process(buffer);
    }
}

void BufferProcessingChain::postprocess(const std::shared_ptr<Buffer>& buffer)
{
    if (const auto processor = get_postprocessor(buffer)) {
        processor->process(buffer);
    }
}

void BufferProcessingChain::process_final(const std::shared_ptr<Buffer>& buffer)
{
    if (const auto processor = get_final_processor(buffer)) {
        processor->process(buffer);
    }
}

void BufferProcessingChain::merge_chain(const std::shared_ptr<BufferProcessingChain>& other)
{
    const auto incoming = other->get_chain();

    m_buffer_processors.update([&incoming](ProcessorLists& lists) {
        for (const auto& [buffer, processors] : incoming) {
            auto& target = lists[buffer];
            target.reserve(target.size() + processors.size());

            for (const auto& processor : processors) {
                if (std::ranges::find(target, processor) == target.end()) {
                    target.push_back(processor);
                }
            }
        }
    });
}

void BufferProcessingChain::optimize_for_tokens(const std::shared_ptr<Buffer>& buffer)
{
    m_buffer_processors.update([this, &buffer](ProcessorLists& lists) {
        const auto slot = lists.find(buffer);
        if (slot == lists.end() || slot->second.empty()) {
            return false;
        }
        auto& processors = slot->second;

        std::vector<std::shared_ptr<BufferProcessor>> compatible_processors;
        std::vector<std::shared_ptr<BufferProcessor>> incompatible_processors;

        for (auto& processor : processors) {
            auto processor_token = processor->get_processing_token();
            if (are_tokens_compatible(m_token_filter_mask, processor_token)) {
                compatible_processors.push_back(processor);
            } else {
                incompatible_processors.push_back(processor);
            }
        }

        processors.clear();

        processors.insert(processors.end(), compatible_processors.begin(), compatible_processors.end());

        if (m_enforcement_strategy != TokenEnforcementStrategy::STRICT && m_enforcement_strategy != TokenEnforcementStrategy::FILTERED) {
            processors.insert(processors.end(), incompatible_processors.begin(), incompatible_processors.end());
        }
        return true;
    });
}

void BufferProcessingChain::cleanup_rejected_processors(const std::shared_ptr<Buffer>& buffer)
{
    const auto rejected = [this](const std::shared_ptr<BufferProcessor>& processor) {
        return !are_tokens_compatible(m_token_filter_mask, processor->get_processing_token());
    };

    if (std::ranges::none_of(get_processors(buffer), rejected)) {
        return;
    }

    m_buffer_processors.update([&buffer, &rejected](ProcessorLists& lists) {
        const auto slot = lists.find(buffer);
        return slot != lists.end() && std::erase_if(slot->second, rejected) > 0;
    });
}

std::vector<TokenCompatibilityReport> BufferProcessingChain::analyze_token_compatibility() const
{
    std::vector<TokenCompatibilityReport> reports;

    const auto lists = m_buffer_processors.read();

    for (const auto& [buffer, processors] : *lists) {
        TokenCompatibilityReport report;
        report.buffer = buffer;
        report.chain_preferred_token = m_token_filter_mask;
        report.enforcement_strategy = m_enforcement_strategy;

        for (const auto& processor : processors) {
            ProcessorTokenInfo info;
            info.processor = processor;
            info.processor_token = processor->get_processing_token();
            info.is_compatible = are_tokens_compatible(m_token_filter_mask, info.processor_token);
            info.will_be_skipped = (m_enforcement_strategy == TokenEnforcementStrategy::OVERRIDE_SKIP && !info.is_compatible);
            info.pending_removal = (m_enforcement_strategy == TokenEnforcementStrategy::OVERRIDE_REJECT && !info.is_compatible);

            report.processor_infos.push_back(info);
        }

        reports.push_back(report);
    }

    return reports;
}

bool BufferProcessingChain::validate_all_processors(std::vector<std::string>* incompatibility_reasons) const
{
    bool all_compatible = true;

    const auto lists = m_buffer_processors.read();

    for (const auto& [buffer, processors] : *lists) {
        for (const auto& processor : processors) {
            auto processor_token = processor->get_processing_token();
            if (!are_tokens_compatible(m_token_filter_mask, processor_token)) {
                all_compatible = false;
                if (incompatibility_reasons) {
                    incompatibility_reasons->push_back(
                        "Processor with token " + std::to_string(static_cast<uint32_t>(processor_token)) + " incompatible with chain preferred token " + std::to_string(static_cast<uint32_t>(m_token_filter_mask)));
                }
            }
        }
    }

    return all_compatible;
}

void BufferProcessingChain::enforce_chain_token_on_processors()
{
    const auto lists = m_buffer_processors.read();

    for (const auto& [buffer, processors] : *lists) {
        for (const auto& processor : processors) {
            auto processor_token = processor->get_processing_token();
            if (processor_token != m_token_filter_mask && are_tokens_compatible(m_token_filter_mask, processor_token)) {

                try {
                    processor->set_processing_token(m_token_filter_mask);
                } catch (const std::exception& e) {
                    error_rethrow(Journal::Component::Buffers, Journal::Context::BufferProcessing,
                        std::source_location::current(),
                        "Failed to enforce chain token on processor: " + std::string(e.what()));
                }
            }
        }
    }
}

bool BufferProcessingChain::queue_pending_processor_op(
    const std::shared_ptr<BufferProcessor>& processor,
    const std::shared_ptr<Buffer>& buffer,
    bool is_addition,
    bool search_all_slots,
    std::string* rejection_reason)
{
    if (m_pending_ops.push({ processor, buffer, is_addition, search_all_slots })) {
        return true;
    }

    if (rejection_reason && is_addition) {
        *rejection_reason = "Processor operation queue full";
    }
    return false;
}

}
