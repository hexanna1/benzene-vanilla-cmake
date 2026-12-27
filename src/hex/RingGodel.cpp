//----------------------------------------------------------------------------
/** @file RingGodel.cpp */
//----------------------------------------------------------------------------

#include "RingGodel.hpp"
#include "Pattern.hpp"

using namespace benzene;

//----------------------------------------------------------------------------

RingGodel::GlobalData::GlobalData()
{
    // Compute scores adjusted by slice
    for (int s = 0; s < Pattern::NUM_SLICES; ++s) 
    {
        for (ColorIterator color; color; ++color) 
            color_slice_score[*color].push_back
                (AdjustScoreBySlice(Score(*color), s));
        mask_slice_score.push_back(AdjustScoreBySlice(SLICE_MASK, s));
    }
    // Compute the empty ring godel
    empty = 0;
    for (int s = 0; s < Pattern::NUM_SLICES; ++s)
        empty |= color_slice_score[EMPTY][s];
}

//----------------------------------------------------------------------------

RingGodel::RingGodel()
    : m_value(0)
{
}

RingGodel::RingGodel(int value)
    : m_value(value)
{
}

RingGodel::~RingGodel()
{
}

RingGodel::GlobalData& RingGodel::GetGlobalData()
{
    static GlobalData s_data;
    return s_data;
}

void RingGodel::AddColorToSlice(int slice, HexColor color)
{
    m_value |= GetGlobalData().color_slice_score[color][slice];
}

void RingGodel::RemoveColorFromSlice(int slice, HexColor color)
{
    m_value &= ~GetGlobalData().color_slice_score[color][slice];
}

void RingGodel::SetSliceToColor(int slice, HexColor color)
{
    // zero the slice 
    m_value &=~GetGlobalData().mask_slice_score[slice];

    // set slice to color
    m_value |= GetGlobalData().color_slice_score[color][slice];
}

void RingGodel::SetEmpty()
{
    m_value = GetGlobalData().empty;
}

std::size_t RingGodel::Index() const
{
    // The empty slice ranks first.
    const unsigned value = m_value;
    unsigned sliceMask = 0;
    std::size_t index = 0;
    for (int slice = 0; slice < Pattern::NUM_SLICES; ++slice)
    {
        const int offset = slice * BITS_PER_SLICE;
        sliceMask |= 1u << offset;
        index |= ((value >> (offset + 1)) & 3u) << (slice * 2);
    }
    const unsigned occupied = (value >> 1) | (value >> 2);
    if (((value ^ occupied) & sliceMask) != sliceMask)
        return std::size_t(-1);
    return index;
}

//----------------------------------------------------------------------------

PatternRingGodel::PatternRingGodel()
    : RingGodel(),
      m_mask(0)
{
}

PatternRingGodel::~PatternRingGodel()
{
}

void PatternRingGodel::SetEmpty()
{
    RingGodel::SetEmpty();
    m_mask = 0;
}

void PatternRingGodel::AddSliceToMask(int slice)
{
    m_mask |= AdjustScoreBySlice(SLICE_MASK, slice);
}
    
bool PatternRingGodel::MatchesGodel(const RingGodel& other) const
{
    // check that on our mask the colors in other's slices are
    // supersets of our slices.
    int other_ring = other.Value() & m_mask;
    return (other_ring & m_value) == (m_value & m_mask);
}

//----------------------------------------------------------------------------

RingGodel::ValidGodelData& RingGodel::GetValidGodelData()
{
    static ValidGodelData s_valid_godels;
    return s_valid_godels;
}

const std::vector<RingGodel>& RingGodel::ValidGodels()
{
    return GetValidGodelData().valid_godel;
}

/** Computes the set of valid godels. This skips godels where a slice
    is empty and either black or white. */
RingGodel::ValidGodelData::ValidGodelData()
{
    const int count = 1 << (2 * Pattern::NUM_SLICES);
    valid_godel.reserve(count);
    for (int index = 0; index < count; ++index)
    {
        int value = 0;
        for (int slice = 0; slice < Pattern::NUM_SLICES; ++slice)
        {
            const int colors = (index >> (slice * 2)) & 3;
            const int bits = colors ? colors << 1 : Score(EMPTY);
            value |= AdjustScoreBySlice(bits, slice);
        }
        valid_godel.emplace_back(value);
    }
}

//----------------------------------------------------------------------------
