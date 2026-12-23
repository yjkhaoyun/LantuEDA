#pragma once

class PCB_EDIT_FRAME;

namespace LantuAutorouter
{

/**
 * 打开 LantuEDA 规则配置弹窗并启动内置 Freerouting 渐进式自动布线
 */
void ShowDialog( PCB_EDIT_FRAME* aFrame );

} // namespace LantuAutorouter