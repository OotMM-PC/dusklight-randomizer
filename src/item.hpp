#pragma once

#include <dolphin/types.h>

#include "d/d_item_data.h"

#include <span>

namespace randomizer::item {
void exec_item_get(u8 item_no);
int check_item_get(u8 item_no, int param);

void apply_item_data_tables();
void restore_item_data_tables();
void show_item_as(u8 item_no, u8 display_no);
void show_item_model(u8 item_no, u8 display_no, const char* arc, s16 bmd, s16 btp);
void set_texture_scale(u8 item_no, u8 percent);
std::span<const dItem_itemResource> item_resources();
} // namespace randomizer::item
