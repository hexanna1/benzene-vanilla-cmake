//----------------------------------------------------------------------------
/** @file BitsetMapBase.hpp */
//----------------------------------------------------------------------------

#ifndef BITSETMAP_HPP
#define BITSETMAP_HPP

#include <deque>
#include "Hex.hpp"
#include "BenzeneBitset.hpp"
#include "BitsetIterator.hpp"

_BEGIN_BENZENE_NAMESPACE_

//----------------------------------------------------------------------------

template <class T>
class BitsetMapBase
{
public:
    T* operator[](HexPoint x) const;
    T* Put(HexPoint x, T* entry = new T());
    void Remove(HexPoint x);

    bitset_t Entries() const;

protected:
    T* At(HexPoint x) const;
    void ResetEntries();

private:
    bitset_t m_set;
    T* m_entries[BITSETSIZE];
};

template <class T>
class BitsetMap : public BitsetMapBase<T>
{
public:
    void Delete(HexPoint x);
    ~BitsetMap();
    void Reset();
    using BitsetMapBase<T>::At;
    using BitsetMapBase<T>::Remove;
    using BitsetMapBase<T>::Entries;
private:
    using BitsetMapBase<T>::ResetEntries;
    void Destroy();
};

template <class T>
class BitsetUPairMap
{
public:
    class Nbs : public BitsetMapBase<T>
    {
    public:
        using BitsetMapBase<T>::At;
        using BitsetMapBase<T>::Entries;
        using BitsetMapBase<T>::ResetEntries;
    };

    BitsetUPairMap() : m_used(0) { }
    void Reset();

    const Nbs& operator[](HexPoint x) const;
    template <class... Args>
    T* Put(HexPoint x, HexPoint y, const Args&... args);
    void Delete(HexPoint x, HexPoint y, T* xy_entry);
    void Delete(HexPoint x, HexPoint y);

    class Backup
    {
    public:
        void Create(BitsetUPairMap& map);
        void Restore(BitsetUPairMap& map);
    private:
        struct TEntry
        {
            TEntry(HexPoint y, const T* t);
            HexPoint y;
            T t;
        };
        struct NbsEntry
        {
            NbsEntry(HexPoint x);
            HexPoint x;
            std::vector<TEntry> entries;
        };
        std::vector<NbsEntry> data;
    };

private:
    Nbs m_xmap[BITSETSIZE];

    // A deque keeps entry addresses stable as the pool grows.
    std::deque<T> m_pool;
    std::size_t m_used;
    std::vector<T*> m_unused;

    T* Acquire(HexPoint x, HexPoint y);
};

template <class T>
inline T* BitsetMapBase<T>::At(HexPoint x) const
{
    // Slots outside m_set may be uninitialized.
    return m_set.test(x) ? m_entries[x] : nullptr;
}

template <class T>
inline T* BitsetMapBase<T>::operator[](HexPoint x) const
{
    return At(x);
}

template <class T>
inline T* BitsetMapBase<T>::Put(HexPoint x, T* entry)
{
    m_set.set(x);
    m_entries[x] = entry;
    return entry;
}

template <class T>
inline void BitsetMapBase<T>::ResetEntries()
{
    m_set.reset();
}

template <class T>
inline void BitsetMapBase<T>::Remove(HexPoint x)
{
    m_set.reset(x);
}

template <class T>
inline bitset_t BitsetMapBase<T>::Entries() const
{
    return m_set;
}

template <class T>
inline void BitsetMap<T>::Delete(HexPoint x)
{
    delete At(x);
    Remove(x);
}

template <class T>
inline void BitsetMap<T>::Reset()
{
    Destroy();
    ResetEntries();
}

template <class T>
inline void BitsetMap<T>::Destroy()
{
    for (BitsetIterator i(Entries()); i; ++i)
        delete At(*i);
}

template <class T>
inline BitsetMap<T>::~BitsetMap()
{
    Destroy();
}

template <class T>
inline void BitsetUPairMap<T>::Reset()
{
    for (int i = 0; i < BITSETSIZE; i++)
        m_xmap[i].ResetEntries();
    m_used = 0;
    m_unused.clear();
}

template <class T>
inline const typename BitsetUPairMap<T>::Nbs& BitsetUPairMap<T>::operator[](HexPoint x) const
{
    return m_xmap[x];
}

template <class T>
inline T* BitsetUPairMap<T>::Acquire(HexPoint x, HexPoint y)
{
    T* entry;
    if (m_unused.empty())
    {
        if (m_used == m_pool.size())
            m_pool.emplace_back();
        entry = &m_pool[m_used++];
    }
    else
    {
        entry = m_unused.back();
        m_unused.pop_back();
    }
    m_xmap[x].Put(y, entry);
    m_xmap[y].Put(x, entry);
    return entry;
}

template <class T>
template <class... Args>
inline T* BitsetUPairMap<T>::Put(HexPoint x, HexPoint y, const Args&... args)
{
    T* entry = Acquire(x, y);
    entry->Reset(args...);
    return entry;
}

template <class T>
inline void BitsetUPairMap<T>::Delete(HexPoint x, HexPoint y, T* xy_entry)
{
    m_unused.push_back(xy_entry);
    m_xmap[x].Remove(y);
    m_xmap[y].Remove(x);
}

template <class T>
inline void BitsetUPairMap<T>::Delete(HexPoint x, HexPoint y)
{
    T* entry = m_xmap[x][y];
    if (entry)
        Delete(x, y, entry);
}

template <class T>
inline BitsetUPairMap<T>::Backup::TEntry::TEntry(HexPoint y, const T* t)
    : y(y), t(*t)
{
}

template <class T>
inline BitsetUPairMap<T>::Backup::NbsEntry::NbsEntry(HexPoint x)
    : x(x)
{
}

template <class T>
inline void BitsetUPairMap<T>::Backup::Create(BitsetUPairMap& map)
{
    for (int x = 0; x < BITSETSIZE; x++)
    {
        const Nbs& nbs = map[(HexPoint)x];
        if (nbs.Entries().none())
            continue;
        data.emplace_back((HexPoint)x);
        NbsEntry& entry = data.back();
        for (BitsetIterator y(nbs.Entries()); y && *y <= x; ++y)
            entry.entries.emplace_back(*y, nbs[*y]);
    }
}

template <class T>
inline void BitsetUPairMap<T>::Backup::Restore(BitsetUPairMap& map)
{
    map.Reset();
    for (typename std::vector<NbsEntry>::iterator entry = data.begin();
         entry != data.end(); ++entry)
        for (typename std::vector<TEntry>::iterator i = entry->entries.begin();
            i != entry->entries.end(); ++i)
            *map.Acquire(entry->x, i->y) = std::move(i->t);
}

//----------------------------------------------------------------------------

_END_BENZENE_NAMESPACE_

#endif // BITSET_MAP_HPP
