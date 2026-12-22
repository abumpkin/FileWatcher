#pragma once

namespace fw {

    // 不带参数运行 fwcli 时显示的主界面：快捷调用占用查询 / 文件监控界面、
    // 右键菜单分项管理（按菜单项单独添加/修复/移除）、用户提示与帮助。
    // 阻塞直到窗口关闭；正常关闭返回 0，窗口创建失败返回 1。
    // 需要在有桌面会话的交互式进程里调用。
    int run_main_interface();

} // namespace fw
