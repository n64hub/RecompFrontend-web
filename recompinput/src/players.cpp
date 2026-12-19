#include "recompinput/recompinput.h"
#include "recompinput/players.h"
#include "recompinput/profiles.h"
#include "recompinput/input_events.h"
#include "ultramodern/ultramodern.hpp"
#include "composites/ui_assign_players_modal.h"
#include "config/ui_config_page_controls.h"

namespace recompinput {

void Player::button_pressed() {
    last_button_press_timestamp = ultramodern::time_since_start();
}

using players_array = std::array<Player, max_num_players_supported>;
class PlayerArray : public players_array {
private:
    size_t count = 0;
public:
    PlayerArray() : players_array{}, count(0) {}
    PlayerArray(const PlayerArray& other) : players_array(other), count(other.count) {}

    size_t get_count() const {
        return count;
    }

    void add_keyboard_player() {
        if (count < max_num_players_supported) {
            Player &player = (*this)[count++];
            player = Player();
            player.keyboard_enabled = true;
            player.button_pressed();
        }
    }

    void add_controller_player(SDL_GameController* controller) {
        if (count < max_num_players_supported) {
            Player &player = (*this)[count++];
            player = Player();
            player.controller = controller;
            player.button_pressed();
        }
    }

    bool player_is_assigned(int player_index) const {
        return player_index >= 0 && player_index < max_num_players_supported && player_index < count;
    }
};

static struct {
    bool single_player_mode = false;
    bool is_assigning = false;
    size_t min_players = 1;
    size_t max_players = 4;
    PlayerArray players;
    PlayerArray temp_players;

    PlayerArray& get_player_array(bool temp) {
        return temp ? temp_players : players;
    }

    bool queue_close_player_assignment_modal = false;
} PlayerState;

size_t players::get_number_of_assigned_players() {
    return PlayerState.players.get_count();
}

size_t players::get_max_number_of_players() {
    if (PlayerState.single_player_mode) {
        return 1;
    }
    return PlayerState.max_players;
}

bool players::is_single_player_mode() {
#ifdef RECOMPINPUT_SINGLE_PLAYER_UNTIL_ASSIGNED
    // Until players are assigned a multiplayer game plays as single-player mode: every controller and the keyboard are
    // player 1, with the single-player profiles, and the controls page shows them with its Assign players button
    // (get_max_number_of_players stays the game's). Upstream's port 1 had only the keyboard then, and no controller
    // reached the game until one was assigned: a game played alone needed the assignment first, a pad on its own too.
    // A game that asks for more players than one (set_player_count_range(2, 2) as a game's 2P mode is chosen)
    // is no single-player game while nobody is assigned, so has_enough_players_assigned is false and the UI opens
    // Assign Players for it, as upstream's does: else its second player had no input and its menus waited for them.
    return PlayerState.single_player_mode || (PlayerState.players.get_count() == 0 && PlayerState.min_players <= 1);
#else
    return PlayerState.single_player_mode;
#endif
}

void players::set_single_player_mode(bool single_player) {
    if (!single_player && single_player != PlayerState.single_player_mode) {
        purge_deferred_controller_profiles();
    }

    PlayerState.single_player_mode = single_player;
}

void players::set_min_number_of_players(size_t min_players) {
    assert(min_players >= 1 && min_players <= PlayerState.max_players);
    PlayerState.min_players = min_players;
}

void players::set_max_number_of_players(size_t max_players) {
    assert(max_players >= PlayerState.min_players && max_players <= recompinput::max_num_players_supported);
    PlayerState.max_players = max_players;
}

void players::set_player_count_range(size_t min_players, size_t max_players) {
    assert(min_players >= 1 && max_players <= recompinput::max_num_players_supported && min_players <= max_players);
    PlayerState.min_players = min_players;
    PlayerState.max_players = max_players;
}

const recompinput::Player& players::get_player(int player_index, bool temp_player) {
    return PlayerState.get_player_array(temp_player)[player_index];
}

bool players::get_player_is_assigned(int player_index, bool temp_player) {
    return PlayerState.get_player_array(temp_player).player_is_assigned(player_index);
}

bool players::has_enough_players_assigned() {
    return PlayerState.players.get_count() >= PlayerState.min_players;
}

// RECOMPINPUT_RECONNECT_PLAYERS: a controller that comes back (a cable pulled and plugged in again, a wireless pad's
// drop) is a new SDL controller with a new instance id, while its player still held the one that went, which reads
// nothing once it is detached: that player had no input until players were assigned again. The player whose
// controller is detached and of the same identity as the one that came back (the hash its profile is kept under) gets
// the new one, among the assigned players and those being assigned. Two pads of one model are one identity (a browser
// gives no serial), so either one plugged in again goes to the first such player.
void players::reconnect_player_controller(SDL_GameController* controller) {
#ifdef RECOMPINPUT_RECONNECT_PLAYERS
    uint64_t hash = profiles::get_guid_from_sdl_controller(controller).hash;
    for (PlayerArray* player_array : { &PlayerState.players, &PlayerState.temp_players }) {
        for (size_t i = 0; i < player_array->get_count(); i++) {
            Player& player = (*player_array)[i];
            if (player.controller != nullptr && player.controller != controller &&
                !SDL_GameControllerGetAttached(player.controller) &&
                profiles::get_guid_from_sdl_controller(player.controller).hash == hash) {
                if (player_array == &PlayerState.players) {
                    printf("  Back as player %zu's controller\n", i + 1);
                }
                player.controller = controller;
                break;
            }
        }
    }
#else
    (void)controller;
#endif
}

InputDevice players::get_player_input_device(int player_index, bool temp_player) {
    auto player_array = PlayerState.get_player_array(temp_player);
    if (!player_array.player_is_assigned(player_index)) {
        return InputDevice::COUNT;
    }

    const auto& assigned_player = player_array[player_index];
    if (assigned_player.controller != nullptr) {
        return InputDevice::Controller;
    } else if (assigned_player.keyboard_enabled) {
        return InputDevice::Keyboard;
    } else {
        return InputDevice::COUNT;
    }
}

// playerassignment start

bool playerassignment::is_active() {
    return PlayerState.is_assigning;
}

void playerassignment::start(void) {
    PlayerState.is_assigning = true;
    PlayerState.temp_players = PlayerArray{};
}

void playerassignment::stop(void) {
    PlayerState.is_assigning = false;
}

void playerassignment::stop_and_close_modal() {
    playerassignment::stop();
    PlayerState.queue_close_player_assignment_modal = true;
}

void playerassignment::commit_player_assignment() {
    stop_and_close_modal();

    PlayerState.players = PlayerState.temp_players;
    for (int i = 0; i < players::get_number_of_assigned_players(); i++) {
        Player &player = PlayerState.players[i];
        if (player.controller != nullptr) {
            int cont_profile_index = profiles::get_controller_profile_index_from_sdl_controller(player.controller);
            if (cont_profile_index >= 0) {
                profiles::set_input_profile_for_player(i, cont_profile_index, InputDevice::Controller);
            }
        } else {
            profiles::set_input_profile_for_player(i, profiles::get_or_create_mp_keyboard_profile_index(i), InputDevice::Keyboard);
        }
    }
}

void playerassignment::add_keyboard_player() {
    PlayerState.temp_players.add_keyboard_player();
}

bool playerassignment::met_assignment_requirements() {
    return PlayerState.temp_players.get_count() >= PlayerState.min_players;
}

bool playerassignment::is_blocking_input() {
    return playerassignment::is_active() && !playerassignment::met_assignment_requirements();
}

bool playerassignment::is_player_currently_assigning(int player_index) {
    return playerassignment::is_active() && player_index == (int)(PlayerState.temp_players.get_count());
}

bool playerassignment::was_keyboard_assigned() {
    size_t num_temp = PlayerState.temp_players.size();
    if (num_temp == 0) {
        return false;
    }

    for (size_t i = 0; i < num_temp; i++) {
        if (PlayerState.temp_players[i].keyboard_enabled) {
            return true;
        }
    }

    return false;
}

std::chrono::steady_clock::duration playerassignment::get_player_time_since_last_button_press(int player_index) {
    if (!PlayerState.temp_players.player_is_assigned(player_index)) {
        return std::chrono::steady_clock::duration::zero();
    }
    return ultramodern::time_since_start() - PlayerState.temp_players[player_index].last_button_press_timestamp;
}

void playerassignment::process_sdl_event(SDL_Event* event) {
    if (PlayerState.queue_close_player_assignment_modal) {
        recompui::AssignPlayersModal::close();
        PlayerState.queue_close_player_assignment_modal = false;
        if (recompui::controls_page != nullptr) {
            recompui::controls_page->force_update();
        }
        return;
    }

    if (!playerassignment::is_active()) {
        return;
    }

    switch (event->type) {
    case SDL_EventType::SDL_KEYDOWN: {
        SDL_KeyboardEvent* keyevent = &event->key;

        switch (keyevent->keysym.scancode) {
        case SDL_Scancode::SDL_SCANCODE_ESCAPE:
            // TODO: Restore previous assignment?
            playerassignment::stop();
            return;
        case SDL_Scancode::SDL_SCANCODE_RIGHT:
        case SDL_Scancode::SDL_SCANCODE_LEFT:
        case SDL_Scancode::SDL_SCANCODE_UP:
        case SDL_Scancode::SDL_SCANCODE_DOWN:
            break;
        default:
            if (playerassignment::was_keyboard_assigned()) {
                for (size_t i = 0; i < PlayerState.temp_players.size(); i++) {
                    if (PlayerState.temp_players[i].keyboard_enabled && PlayerState.temp_players[i].controller == nullptr) {
                        PlayerState.temp_players[i].button_pressed();
                    }
                }
            } else {
                playerassignment::add_keyboard_player();
            }
            break;
        }
        break;
    }
    case SDL_EventType::SDL_CONTROLLERBUTTONDOWN: {
        SDL_ControllerButtonEvent* button_event = &event->cbutton;
        SDL_JoystickID joystick_id = button_event->which;
        auto controller = recompinput::get_controller_from_joystick_id(joystick_id);

        bool can_be_mapped = true;
        for (size_t i = 0; i < PlayerState.temp_players.size(); i++) {
            if (PlayerState.temp_players[i].controller == controller) {
                can_be_mapped = false;
                PlayerState.temp_players[i].button_pressed();
                break;
            }
        }

        if (can_be_mapped) {
            PlayerState.temp_players.add_controller_player(controller);
        }

        break;
    }
    }
}
// player assignment end

}
