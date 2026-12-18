// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include "Filter.hpp"
#ifndef CITADEL_EXCLUDE_FORMANT_FILTER
#include "filters/FormantFilter.hpp"
#endif
#include "filters/LadderFilter.hpp"
#include "filters/SteinerFilter.hpp"
#include "filters/SvfFilter.hpp"
#include "filters/WaspFilter.hpp"

namespace bunker_dsp
{

/**
 * @brief Zero-heap bank of swappable filter models (indices 1..4; 0 = Stock DJ bypass/host fallback).
 */
class FilterBank
{
public:
    void Init(uint32_t sample_rate)
    {
        for (Filter *f : models_)
        {
            f->Init(sample_rate);
        }
    }

    void SetModel(FilterModel model)
    {
        if (model != active_model_)
        {
            active_model_ = model;
            if (Filter *f = Active())
            {
                f->Reset();
            }
        }
    }

    FilterModel GetModel() const { return active_model_; }

    void SetKnobBehavior(KnobBehavior behavior)
    {
        for (Filter *f : models_)
        {
            f->SetKnobBehavior(behavior);
        }
    }

    Filter *Active()
    {
        return Get(active_model_);
    }

    Filter *Get(FilterModel model)
    {
        switch (model)
        {
        case FilterModel::SVF:
            return &svf_;
        case FilterModel::LADDER_24DB:
            return &ladder_;
        case FilterModel::WASP:
            return &wasp_;
#ifndef CITADEL_EXCLUDE_FORMANT_FILTER
        case FilterModel::FORMANT:
            return &formant_;
#endif
        case FilterModel::STEINER_PARKER:
            return &steiner_;
        default:
            return nullptr;
        }
    }

private:
    FilterModel active_model_ = FilterModel::STOCK_DJ;
    SvfFilter svf_;
    LadderFilter ladder_;
    WaspFilter wasp_;
#ifndef CITADEL_EXCLUDE_FORMANT_FILTER
    FormantFilter formant_;
    SteinerFilter steiner_;
    std::array<Filter *, 5> models_{&svf_, &ladder_, &wasp_, &formant_, &steiner_};
#else
    SteinerFilter steiner_;
    std::array<Filter *, 4> models_{&svf_, &ladder_, &wasp_, &steiner_};
#endif
};

} // namespace bunker_dsp
