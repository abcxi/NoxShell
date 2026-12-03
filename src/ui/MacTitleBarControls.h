#pragma once

#include <functional>

class QMainWindow;
class QTabBar;
class QWidget;

namespace noxshell::ui {

void applyMacApplicationAppearance(int themeMode);
void bringMacDialogToFront(QWidget *dialog);
bool installMacTitleBarControls(QMainWindow *window,
    std::function<void()> openServerManager,
    std::function<void()> openTerminalSettings,
    std::function<void(int)> selectTheme,
    int themeMode);
void updateMacTitleBarSessionTabs(QMainWindow *window, QTabBar *tabs);
void updateMacTitleBarTheme(QMainWindow *window, int themeMode);

} // namespace noxshell::ui
