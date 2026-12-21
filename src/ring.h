#pragma once

#include "common.h"

#include <deque>
#include <mutex>

class PacketRing {
public:
    explicit PacketRing(int64_t keepFrames) : keep_(keepFrames) {}

    void push(Packet p) {
        std::lock_guard<std::mutex> lk(m_);
        if (p.frame < min_) return;
        if (q_.empty() && !p.idr) return;          // a clip must start on an IDR
        bytes_ += p.data->size();
        if (p.idr) idrs_.push_back(p.frame);
        q_.push_back(std::move(p));
        trim();
    }

    void restart(int64_t from) {
        std::lock_guard<std::mutex> lk(m_);
        q_.clear();
        idrs_.clear();
        bytes_ = 0;
        min_ = from;
    }

    std::vector<Packet> snapshot(int64_t frames) const {
        std::lock_guard<std::mutex> lk(m_);
        std::vector<Packet> out;
        if (q_.empty()) return out;
        const int64_t cut = q_.back().frame - frames + 1;
        size_t start = 0;
        for (size_t i = 0; i < q_.size(); ++i) {
            if (q_[i].frame > cut) break;
            if (q_[i].idr) start = i;
        }
        out.assign(q_.begin() + (ptrdiff_t)start, q_.end());
        return out;
    }

    void stats(double fps, double& seconds, double& megabytes) const {
        std::lock_guard<std::mutex> lk(m_);
        seconds = q_.empty() ? 0.0 : (q_.back().frame - q_.front().frame + 1) / fps;
        megabytes = bytes_ / 1e6;
    }

private:
    void trim() {
        const int64_t newest = q_.back().frame;
        while (idrs_.size() >= 2 && idrs_[1] <= newest - keep_ + 1) {
            const int64_t nextIdr = idrs_[1];
            while (!q_.empty() && !(q_.front().idr && q_.front().frame == nextIdr)) {
                bytes_ -= q_.front().data->size();
                q_.pop_front();
            }
            idrs_.pop_front();
        }
    }

    mutable std::mutex  m_;
    std::deque<Packet>  q_;
    std::deque<int64_t> idrs_;
    int64_t             keep_;
    int64_t             min_ = INT64_MIN;
    size_t              bytes_ = 0;
};
