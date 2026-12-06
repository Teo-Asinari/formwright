// The paint buffer's custom surface relief (GpuScenePack::paint): word 2
// is its ReliefPack table's first word, word 3 its tiles' (0 for none).
uint relief_t(uint i) {
  uint base = paint_word(2);
  return base == 0u ? 0u : paint_word(int(base + i));
}
uint relief_w(uint i) { return paint_word(int(paint_word(3) + i)); }
