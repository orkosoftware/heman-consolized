#pragma once
namespace activity {
void create();
void on_start();
void on_resume();
void on_pause();
void on_stop();
void on_destroy();
void on_focus(bool f);
void on_window_created();
void on_window_destroyed();
void on_input_queue_created();
bool finished();
}
