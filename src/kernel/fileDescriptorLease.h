#pragma once
#include <memory>
#include <mutex>
#include <vector>
#include <utility>

namespace Libs::LibKernel::FileSystem {
// A published descriptor owns a fully initialized file. Acquiring a lease
// pins its identity even if close detaches and reuses the numeric descriptor.
template<class T, int First = 3>
class FileDescriptorLeaseTable {
public:
    using Lease = std::shared_ptr<T>;
    int Install(Lease file) {
        std::lock_guard lock(m_mutex);
        for (size_t i=0; i<m_files.size(); ++i) {
            if (!m_files[i]) { m_files[i]=std::move(file); return static_cast<int>(i)+First; }
        }
        m_files.push_back(std::move(file));
        return static_cast<int>(m_files.size()-1)+First;
    }
    Lease Get(int fd) {
        std::lock_guard lock(m_mutex);
        if (fd<First || static_cast<size_t>(fd-First)>=m_files.size()) return {};
        return m_files[fd-First];
    }
    Lease Remove(int fd) {
        std::lock_guard lock(m_mutex);
        if (fd<First || static_cast<size_t>(fd-First)>=m_files.size()) return {};
        return std::exchange(m_files[fd-First], {});
    }
    template<class Predicate>
    Lease Find(Predicate pred) {
        std::lock_guard lock(m_mutex);
        for (const auto& file:m_files) if (file && pred(*file)) return file;
        return {};
    }
    void CloseAll() {
        std::vector<Lease> detached;
        { std::lock_guard lock(m_mutex); detached.swap(m_files); }
    }
private:
    std::mutex m_mutex;
    std::vector<Lease> m_files;
};
}
