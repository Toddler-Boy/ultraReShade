/*
 * Copyright (C) 2022 Patrick Mours
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "runtime.hpp"
#include "runtime_effect.hpp"
#include "dll_log.hpp"
#include "addon_manager.hpp"
#include <cassert>
#include <algorithm> // std::all_of, std::copy_n, std::find, std::find_if, std::for_each, std::remove_if

// Key state bits: 0x80 down, 0x10 pressed since the last frame, 0x08 changed since the last frame, 0x04 pressed while keyboard input was blocked
static uint8_t key_state_down(uint8_t state)
{
	return 0x88 | (state & 0x10) | ((state & 0x80) == 0 ? 0x10 : 0);
}
static uint8_t key_state_up(uint8_t state, bool up_alone_is_press = false)
{
	return 0x08 | (state & 0x10) | ((up_alone_is_press && (state & 0x80) == 0) ? 0x10 : 0);
}

bool reshade::runtime::is_key_down(uint32_t keycode) const
{
	assert(keycode < std::size(_keys));
	return keycode < std::size(_keys) && (_keys[keycode] & 0x80) == 0x80;
}
bool reshade::runtime::is_key_pressed(uint32_t keycode) const
{
	assert(keycode < std::size(_keys));
	return keycode > 0 && keycode < std::size(_keys) && (_keys[keycode] & 0x10) == 0x10;
}
bool reshade::runtime::is_key_pressed(uint32_t keycode, bool ctrl, bool shift, bool alt) const
{
	if (keycode == 0)
		return false;

	const bool key_down = is_key_pressed(keycode), ctrl_down = is_key_down(0x11), shift_down = is_key_down(0x10), alt_down = is_key_down(0x12);
	if (_force_shortcut_modifiers) // Modifier state is required to match
		return key_down && (ctrl == ctrl_down && shift == shift_down && alt == alt_down);
	else // Modifier state is optional and only has to match when down
		return key_down && (!ctrl || ctrl_down) && (!shift || shift_down) && (!alt || alt_down);
}
bool reshade::runtime::is_key_released(uint32_t keycode) const
{
	assert(keycode < std::size(_keys));
	return keycode > 0 && keycode < std::size(_keys) && (_keys[keycode] & 0x88) == 0x08;
}
bool reshade::runtime::is_key_repeated(uint32_t keycode) const
{
	assert(keycode < std::size(_keys));
	return keycode < std::size(_keys) && (_last_keys[keycode] & 0x80) == 0x80 && (_keys[keycode] & 0x80) == 0x80;
}

uint32_t reshade::runtime::last_key_pressed() const
{
	for (uint32_t i = 0x04; i < std::size(_keys); i++)
		if (is_key_pressed(i))
			return i;
	return 0;
}
uint32_t reshade::runtime::last_key_released() const
{
	for (uint32_t i = 0x04; i < std::size(_keys); i++)
		if (is_key_released(i))
			return i;
	return 0;
}

static uint32_t mouse_button_to_keycode(uint32_t button)
{
	assert(button < 5);
	// Mouse buttons map to virtual key codes 0x01 (left), 0x02 (right), 0x04 (middle), 0x05 (X1) and 0x06 (X2), skipping 0x03 (VK_CANCEL)
	return 0x01 + button + (button < 2 ? 0 : 1);
}

bool reshade::runtime::is_mouse_button_down(uint32_t button) const
{
	return is_key_down(mouse_button_to_keycode(button));
}
bool reshade::runtime::is_mouse_button_pressed(uint32_t button) const
{
	return is_key_pressed(mouse_button_to_keycode(button));
}
bool reshade::runtime::is_mouse_button_released(uint32_t button) const
{
	return is_key_released(mouse_button_to_keycode(button));
}

void reshade::runtime::get_mouse_cursor_position(uint32_t *out_x, uint32_t *out_y, int16_t *out_wheel_delta) const
{
	if (out_x != nullptr)
		*out_x = _mouse_position[0];
	if (out_y != nullptr)
		*out_y = _mouse_position[1];
	if (out_wheel_delta != nullptr)
		*out_wheel_delta = _mouse_wheel_delta;
}

void reshade::runtime::set_key_down(uint32_t keycode, unsigned int time)
{
	assert(keycode < std::size(_keys));
	// Remember whether the key down event was blocked, so that the matching key up event can be blocked too (and is passed on otherwise, so that the key does not get stuck for the application)
	_keys[keycode] = key_state_down(_keys[keycode]) | (_block_keyboard ? 0x04 : 0);
	_keys_time[keycode] = time;
}
void reshade::runtime::set_key_up(uint32_t keycode, unsigned int time)
{
	assert(keycode < std::size(_keys));
	_keys[keycode] = key_state_up(_keys[keycode], keycode == 0x2C /* VK_SNAPSHOT */); // Print Screen sends no key down message
	_keys_time[keycode] = time;
}
void reshade::runtime::add_text_input(wchar_t c)
{
	_text_input += c;
}

void reshade::runtime::set_mouse_button_down(uint32_t button)
{
	uint8_t &state = _keys[mouse_button_to_keycode(button)];
	state = key_state_down(state);
}
void reshade::runtime::set_mouse_button_up(uint32_t button)
{
	uint8_t &state = _keys[mouse_button_to_keycode(button)];
	state = key_state_up(state);
}

void reshade::runtime::set_mouse_cursor_position(uint32_t x, uint32_t y)
{
	_mouse_position[0] = x;
	_mouse_position[1] = y;
}
void reshade::runtime::add_mouse_wheel_delta(int16_t delta)
{
	_mouse_wheel_delta += delta;
}

void reshade::runtime::block_input_next_frame()
{
#if RESHADE_GUI
	_block_input_next_frame = true;
#endif
}

void reshade::runtime::enumerate_uniform_variables(const char *effect_name_in, void(*callback)(effect_runtime *runtime, api::effect_uniform_variable variable, void *user_data), void *user_data)
{
	if (is_loading())
		return;

	const std::filesystem::path effect_name = effect_name_in != nullptr ? std::filesystem::u8path(effect_name_in) : std::filesystem::path();

	for (const effect &effect : _effects)
	{
		if (effect_name_in != nullptr && effect.source_file.filename() != effect_name)
			continue;

		for (const uniform &variable : effect.uniforms)
			callback(this, { reinterpret_cast<uintptr_t>(&variable) }, user_data);

		if (effect_name_in != nullptr)
			break;
	}
}

reshade::api::effect_uniform_variable reshade::runtime::find_uniform_variable(const char *effect_name_in, const char *variable_name_in) const
{
	if (is_loading() || variable_name_in == nullptr)
		return { 0 };

	const std::filesystem::path effect_name = effect_name_in != nullptr ? std::filesystem::u8path(effect_name_in) : std::filesystem::path();
	const std::string_view variable_name(variable_name_in);

	for (const effect &effect : _effects)
	{
		if (effect_name_in != nullptr && effect.source_file.filename() != effect_name)
			continue;

		for (const uniform &variable : effect.uniforms)
		{
			if (variable.name == variable_name)
				return { reinterpret_cast<uintptr_t>(&variable) };
		}

		if (effect_name_in != nullptr)
			break;
	}

	return { 0 };
}

void reshade::runtime::get_uniform_variable_type(api::effect_uniform_variable handle, api::format *out_base_type, uint32_t *out_rows, uint32_t *out_columns, uint32_t *out_array_length) const
{
	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		if (out_base_type != nullptr)
		{
			switch (variable->type.base)
			{
			case reshadefx::type::t_bool:
				*out_base_type = api::format::r32_typeless;
				break;
			case reshadefx::type::t_min16int:
				*out_base_type = api::format::r16_sint;
				break;
			case reshadefx::type::t_int:
				*out_base_type = api::format::r32_sint;
				break;
			case reshadefx::type::t_min16uint:
				*out_base_type = api::format::r16_uint;
				break;
			case reshadefx::type::t_uint:
				*out_base_type = api::format::r32_uint;
				break;
			case reshadefx::type::t_min16float:
				*out_base_type = api::format::r16_float;
				break;
			case reshadefx::type::t_float:
				*out_base_type = api::format::r32_float;
				break;
			default:
				*out_base_type = api::format::unknown;
				break;
			}
		}

		if (out_rows != nullptr)
			*out_rows = variable->type.rows;
		if (out_columns != nullptr)
			*out_columns = variable->type.cols;
		if (out_array_length != nullptr)
			*out_array_length = variable->type.array_length;
		return;
	}

	if (out_base_type != nullptr)
		*out_base_type = api::format::unknown;
	if (out_rows != nullptr)
		*out_rows = 0;
	if (out_columns != nullptr)
		*out_columns = 0;
	if (out_array_length != nullptr)
		*out_array_length = 0;
}

void reshade::runtime::get_uniform_variable_name(api::effect_uniform_variable handle, char *value, size_t *size) const
{
	if (size == nullptr)
		return;

	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		if (value == nullptr)
		{
			*size = variable->name.size() + 1;
		}
		else if (*size != 0)
		{
			*size = variable->name.copy(value, *size - 1);
			value[*size] = '\0';
		}
	}
	else
	{
		*size = 0;
	}
}
void reshade::runtime::get_uniform_variable_effect_name(api::effect_uniform_variable handle, char *value, size_t *size) const
{
	if (size == nullptr)
		return;

	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		const std::string effect_name = _effects[variable->effect_index].source_file.filename().u8string();

		if (value == nullptr)
		{
			*size = effect_name.size() + 1;
		}
		else if (*size != 0)
		{
			*size = effect_name.copy(value, *size - 1);
			value[*size] = '\0';
		}
	}
	else
	{
		*size = 0;
	}
}

bool reshade::runtime::get_annotation_bool_from_uniform_variable(api::effect_uniform_variable handle, const char *name_in, bool *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const uniform &variable = *reinterpret_cast<const uniform *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_int(name, i + array_index) != 0;
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = false;
	return false;
}
bool reshade::runtime::get_annotation_float_from_uniform_variable(api::effect_uniform_variable handle, const char *name_in, float *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const uniform &variable = *reinterpret_cast<const uniform *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_float(name, i + array_index);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0.0f;
	return false;
}
bool reshade::runtime::get_annotation_int_from_uniform_variable(api::effect_uniform_variable handle, const char *name_in, int32_t *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const uniform &variable = *reinterpret_cast<const uniform *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_int(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
	return false;
}
bool reshade::runtime::get_annotation_uint_from_uniform_variable(api::effect_uniform_variable handle, const char *name_in, uint32_t *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const uniform &variable = *reinterpret_cast<const uniform *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_uint(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
	return false;
}
bool reshade::runtime::get_annotation_string_from_uniform_variable(api::effect_uniform_variable handle, const char *name_in, char *value, size_t *size) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const uniform &variable = *reinterpret_cast<const uniform *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			const std::string_view annotation = variable.annotation_as_string(name);

			if (size != nullptr)
			{
				if (value == nullptr)
				{
					*size = annotation.size() + 1;
				}
				else if (*size != 0)
				{
					*size = annotation.copy(value, *size - 1);
					value[*size] = '\0';
				}
			}

			return true;
		}
	}

	if (size != nullptr)
		*size = 0;
	return false;
}

void reshade::runtime::reset_uniform_value(api::effect_uniform_variable handle)
{
	const auto variable = reinterpret_cast<uniform *>(handle.handle);
	if (variable == nullptr)
		return;

	reset_uniform_value(*variable);
}

void reshade::runtime::get_uniform_value_bool(api::effect_uniform_variable handle, bool *values, size_t count, size_t array_index) const
{
	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		get_uniform_value(*variable, values, count, array_index);
		return;
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = false;
}
void reshade::runtime::get_uniform_value_float(api::effect_uniform_variable handle, float *values, size_t count, size_t array_index) const
{
	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		get_uniform_value(*variable, values, count, array_index);
		return;
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0.0f;
}
void reshade::runtime::get_uniform_value_int(api::effect_uniform_variable handle, int32_t *values, size_t count, size_t array_index) const
{
	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		get_uniform_value(*variable, values, count, array_index);
		return;
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
}
void reshade::runtime::get_uniform_value_uint(api::effect_uniform_variable handle, uint32_t *values, size_t count, size_t array_index) const
{
	if (const auto variable = reinterpret_cast<const uniform *>(handle.handle))
	{
		get_uniform_value(*variable, values, count, array_index);
		return;
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
}

void reshade::runtime::set_uniform_value_bool(api::effect_uniform_variable handle, const bool *values, size_t count, size_t array_index)
{
	const auto variable = reinterpret_cast<uniform *>(handle.handle);
	if (variable == nullptr)
		return;

	set_uniform_value(*variable, values, count, array_index);
}
void reshade::runtime::set_uniform_value_float(api::effect_uniform_variable handle, const float *values, size_t count, size_t array_index)
{
	const auto variable = reinterpret_cast<uniform *>(handle.handle);
	if (variable == nullptr)
		return;

	set_uniform_value(*variable, values, count, array_index);
}
void reshade::runtime::set_uniform_value_int(api::effect_uniform_variable handle, const int32_t *values, size_t count, size_t array_index)
{
	const auto variable = reinterpret_cast<uniform *>(handle.handle);
	if (variable == nullptr)
		return;

	set_uniform_value(*variable, values, count, array_index);
}
void reshade::runtime::set_uniform_value_uint(api::effect_uniform_variable handle, const uint32_t *values, size_t count, size_t array_index)
{
	const auto variable = reinterpret_cast<uniform *>(handle.handle);
	if (variable == nullptr)
		return;

	set_uniform_value(*variable, values, count, array_index);
}

void reshade::runtime::enumerate_texture_variables(const char *effect_name_in, void(*callback)(effect_runtime *runtime, api::effect_texture_variable variable, void *user_data), void *user_data)
{
	if (is_loading())
		return;

	const std::filesystem::path effect_name = effect_name_in != nullptr ? std::filesystem::u8path(effect_name_in) : std::filesystem::path();

	for (const texture &variable : _textures)
	{
		if (effect_name_in != nullptr &&
			std::find_if(variable.shared.cbegin(), variable.shared.cend(),
				[&](size_t effect_index) {
					return _effects[effect_index].source_file.filename() == effect_name;
				}) == variable.shared.cend())
			continue;

		callback(this, { reinterpret_cast<uintptr_t>(&variable) }, user_data);
	}
}

reshade::api::effect_texture_variable reshade::runtime::find_texture_variable(const char *effect_name_in, const char *variable_name_in) const
{
	if (is_loading() || variable_name_in == nullptr)
		return { 0 };

	const std::filesystem::path effect_name = effect_name_in != nullptr ? std::filesystem::u8path(effect_name_in) : std::filesystem::path();
	const std::string_view variable_name(variable_name_in);

	for (const texture &variable : _textures)
	{
		if (effect_name_in != nullptr &&
			std::find_if(variable.shared.cbegin(), variable.shared.cend(),
				[&](size_t effect_index) {
					return _effects[effect_index].source_file.filename() == effect_name;
				}) == variable.shared.cend())
			continue;

		if (variable.name != variable_name && variable.unique_name != variable_name)
			continue;

		return { reinterpret_cast<uintptr_t>(&variable) };
	}

	return { 0 };
}

void reshade::runtime::get_texture_variable_name(api::effect_texture_variable handle, char *value, size_t *size) const
{
	if (size == nullptr)
		return;

	if (const auto variable = reinterpret_cast<const texture *>(handle.handle))
	{
		if (value == nullptr)
		{
			*size = variable->name.size() + 1;
		}
		else if (*size != 0)
		{
			*size = variable->name.copy(value, *size - 1);
			value[*size] = '\0';
		}
	}
	else
	{
		*size = 0;
	}
}
void reshade::runtime::get_texture_variable_effect_name(api::effect_texture_variable handle, char *value, size_t *size) const
{
	if (size == nullptr)
		return;

	if (handle != 0)
	{
		const texture &variable = *reinterpret_cast<const texture *>(handle.handle);
		const std::string effect_name = _effects[variable.shared[0]].source_file.filename().u8string();

		if (value == nullptr)
		{
			*size = effect_name.size() + 1;
		}
		else if (*size != 0)
		{
			*size = effect_name.copy(value, *size - 1);
			value[*size] = '\0';
		}
	}
	else
	{
		*size = 0;
	}
}

bool reshade::runtime::get_annotation_bool_from_texture_variable(api::effect_texture_variable handle, const char *name_in, bool *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const texture &variable = *reinterpret_cast<const texture *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_int(name, array_index + i) != 0;
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = false;
	return false;
}
bool reshade::runtime::get_annotation_float_from_texture_variable(api::effect_texture_variable handle, const char *name_in, float *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const texture &variable = *reinterpret_cast<const texture *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_float(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0.0f;
	return false;
}
bool reshade::runtime::get_annotation_int_from_texture_variable(api::effect_texture_variable handle, const char *name_in, int32_t *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const texture &variable = *reinterpret_cast<const texture *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_int(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
	return false;
}
bool reshade::runtime::get_annotation_uint_from_texture_variable(api::effect_texture_variable handle, const char *name_in, uint32_t *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const texture &variable = *reinterpret_cast<const texture *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = variable.annotation_as_uint(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
	return false;
}
bool reshade::runtime::get_annotation_string_from_texture_variable(api::effect_texture_variable handle, const char *name_in, char *value, size_t *size) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const texture &variable = *reinterpret_cast<const texture *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(variable.annotations.cbegin(), variable.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != variable.annotations.cend())
		{
			const std::string_view annotation = variable.annotation_as_string(name);

			if (size != nullptr)
			{
				if (value == nullptr)
				{
					*size = annotation.size() + 1;
				}
				else if (*size != 0)
				{
					*size = annotation.copy(value, *size - 1);
					value[*size] = '\0';
				}
			}

			return true;
		}
	}

	if (size != nullptr)
		*size = 0;
	return false;
}

void reshade::runtime::update_texture(api::effect_texture_variable handle, const uint32_t width, const uint32_t height, const void *pixels)
{
	const auto variable = reinterpret_cast<texture *>(handle.handle);
	if (variable == nullptr || variable->resource == 0)
		return;

	update_texture(*variable, width, height, 1, pixels);
}

void reshade::runtime::get_texture_binding(api::effect_texture_variable handle, api::resource_view *out_srv, api::resource_view *out_srv_srgb) const
{
	if (const auto variable = reinterpret_cast<const texture *>(handle.handle))
	{
		if (variable->semantic.empty())
		{
			if (out_srv != nullptr)
				*out_srv = variable->srv[0];
			if (out_srv_srgb != nullptr)
				*out_srv_srgb = variable->srv[1];
		}
		else if (const auto it = _texture_semantic_bindings.find(variable->semantic);
			it != _texture_semantic_bindings.end())
		{
			if (out_srv != nullptr)
				*out_srv = it->second.first;
			if (out_srv_srgb != nullptr)
				*out_srv_srgb = it->second.second;
		}
		return;
	}

	if (out_srv != nullptr)
		*out_srv = { 0 };
	if (out_srv_srgb != nullptr)
		*out_srv_srgb = { 0 };
}

void reshade::runtime::update_texture_bindings(const char *semantic, api::resource_view srv, api::resource_view srv_srgb)
{
	if (srv_srgb == 0)
		srv_srgb = srv;

	if (srv != 0)
	{
		_texture_semantic_bindings[semantic] = { srv, srv_srgb };
	}
	else
	{
		_texture_semantic_bindings.erase(semantic);

		// Overwrite with empty texture, since it is not valid to bind a zero handle
		srv = srv_srgb = _empty_srv;
	}

	// Update texture bindings
	size_t num_bindings = 0;
	for (const effect &effect_data : _effects)
	{
		if (!effect_data.compiled)
			continue;

		// Count bindings of every permutation, since not all permutations may have been created and they may differ in the number of bindings
		for (size_t permutation_index = 0; permutation_index < _effect_permutations.size() && permutation_index < effect_data.permutations.size(); ++permutation_index)
			num_bindings += effect_data.permutations[permutation_index].texture_semantic_to_binding.size();
	}

	std::vector<api::descriptor_table_update> descriptor_writes;
	descriptor_writes.reserve(num_bindings);
	std::vector<api::sampler_with_resource_view> sampler_descriptors(num_bindings);

	for (const effect &effect_data : _effects)
	{
		if (!effect_data.compiled)
			continue;

		for (size_t permutation_index = 0; permutation_index < _effect_permutations.size(); ++permutation_index)
		{
			if (permutation_index >= effect_data.permutations.size())
				break;

			for (const effect::binding &binding : effect_data.permutations[permutation_index].texture_semantic_to_binding)
			{
				if (binding.semantic != semantic)
					continue;

				api::descriptor_table_update &write = descriptor_writes.emplace_back();
				write.table = binding.table;
				write.binding = binding.index;
				write.count = 1;

				if (binding.sampler != 0)
				{
					write.type = api::descriptor_type::sampler_with_resource_view;
					write.descriptors = &sampler_descriptors[--num_bindings];

					sampler_descriptors[num_bindings].sampler = binding.sampler;
				}
				else
				{
					write.type = api::descriptor_type::shader_resource_view;
					write.descriptors = &sampler_descriptors[--num_bindings].view;
				}

				sampler_descriptors[num_bindings].view = binding.srgb ? srv_srgb : srv;
			}
		}
	}

	if (descriptor_writes.empty())
		return; // Avoid waiting on graphics queue when nothing changes

	// Make sure all previous frames have finished before updating descriptors (since they may be in use otherwise)
	if (_is_initialized && (_device->get_api() == api::device_api::d3d12 || _device->get_api() == api::device_api::vulkan))
		_graphics_queue->wait_idle();

	_device->update_descriptor_tables(static_cast<uint32_t>(descriptor_writes.size()), descriptor_writes.data());
}

void reshade::runtime::enumerate_techniques(const char *effect_name_in, void(*callback)(effect_runtime *runtime, api::effect_technique technique, void *user_data), void *user_data)
{
	if (is_loading())
		return;

	const std::filesystem::path effect_name = effect_name_in != nullptr ? std::filesystem::u8path(effect_name_in) : std::filesystem::path();

	for (size_t technique_index : _technique_sorting)
	{
		const technique &technique = _techniques[technique_index];

		if (effect_name_in != nullptr && _effects[technique.effect_index].source_file.filename() != effect_name)
			continue;

		callback(this, { reinterpret_cast<uintptr_t>(&technique) }, user_data);
	}
}

reshade::api::effect_technique reshade::runtime::find_technique(const char *effect_name_in, const char *technique_name_in)
{
	if (is_loading() || technique_name_in == nullptr)
		return { 0 };

	const std::filesystem::path effect_name = effect_name_in != nullptr ? std::filesystem::u8path(effect_name_in) : std::filesystem::path();
	const std::string_view technique_name(technique_name_in);

	for (const technique &technique : _techniques)
	{
		if (effect_name_in != nullptr && _effects[technique.effect_index].source_file.filename() != effect_name)
			continue;

		if (technique.name != technique_name)
			continue;

		return { reinterpret_cast<uintptr_t>(&technique) };
	}

	return { 0 };
}

void reshade::runtime::get_technique_name(api::effect_technique handle, char *value, size_t *size) const
{
	if (size == nullptr)
		return;

	if (const auto tech = reinterpret_cast<const technique *>(handle.handle))
	{
		if (value == nullptr)
		{
			*size = tech->name.size() + 1;
		}
		else if (*size != 0)
		{
			*size = tech->name.copy(value, *size - 1);
			value[*size] = '\0';
		}
	}
	else
	{
		*size = 0;
	}
}
void reshade::runtime::get_technique_effect_name(api::effect_technique handle, char *value, size_t *size) const
{
	if (size == nullptr)
		return;

	if (const auto tech = reinterpret_cast<const technique *>(handle.handle))
	{
		const std::string effect_name = _effects[tech->effect_index].source_file.filename().u8string();

		if (value == nullptr)
		{
			*size = effect_name.size() + 1;
		}
		else if (*size != 0)
		{
			*size = effect_name.copy(value, *size - 1);
			value[*size] = '\0';
		}
	}
	else
	{
		*size = 0;
	}
}

bool reshade::runtime::get_annotation_bool_from_technique(api::effect_technique handle, const char *name_in, bool *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const auto& tech = *reinterpret_cast<const technique *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(tech.annotations.cbegin(), tech.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != tech.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = tech.annotation_as_int(name, array_index + i) != 0;
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = false;
	return false;
}
bool reshade::runtime::get_annotation_float_from_technique(api::effect_technique handle, const char *name_in, float *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const auto &tech = *reinterpret_cast<const technique *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(tech.annotations.cbegin(), tech.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != tech.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = tech.annotation_as_float(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0.0f;
	return false;
}
bool reshade::runtime::get_annotation_int_from_technique(api::effect_technique handle, const char *name_in, int32_t *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const auto &tech = *reinterpret_cast<const technique *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(tech.annotations.cbegin(), tech.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != tech.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = tech.annotation_as_int(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
	return false;
}
bool reshade::runtime::get_annotation_uint_from_technique(api::effect_technique handle, const char *name_in, uint32_t *values, size_t count, size_t array_index) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const auto &tech = *reinterpret_cast<const technique *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(tech.annotations.cbegin(), tech.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != tech.annotations.cend())
		{
			for (size_t i = 0; i < count; ++i)
				values[i] = tech.annotation_as_uint(name, array_index + i);
			return true;
		}
	}

	for (size_t i = 0; i < count; ++i)
		values[i] = 0;
	return false;
}
bool reshade::runtime::get_annotation_string_from_technique(api::effect_technique handle, const char *name_in, char *value, size_t *size) const
{
	if (handle != 0 && name_in != nullptr)
	{
		const auto &tech = *reinterpret_cast<const technique *>(handle.handle);
		const std::string_view name(name_in);

		if (const auto it = std::find_if(tech.annotations.cbegin(), tech.annotations.cend(),
				[&](const reshadefx::effect::annotation &annotation) { return annotation.name == name; });
			it != tech.annotations.cend())
		{
			const std::string_view annotation = tech.annotation_as_string(name);

			if (size != nullptr)
			{
				if (value == nullptr)
				{
					*size = annotation.size() + 1;
				}
				else if (*size != 0)
				{
					*size = annotation.copy(value, *size - 1);
					value[*size] = '\0';
				}
			}

			return true;
		}
	}

	if (size != nullptr)
		*size = 0;
	return false;
}

bool reshade::runtime::get_technique_state(api::effect_technique handle) const
{
	const auto tech = reinterpret_cast<const technique *>(handle.handle);
	if (tech == nullptr)
		return false;

	return tech->enabled;
}
void reshade::runtime::set_technique_state(api::effect_technique handle, bool enabled)
{
	const auto tech = reinterpret_cast<technique *>(handle.handle);
	if (tech == nullptr)
		return;

	if (enabled)
		enable_technique(*tech);
	else
		disable_technique(*tech);

	if (tech->is_route)
		_route_technique_states[tech->name + '@' + _effects[tech->effect_index].source_file.filename().u8string()] = tech->enabled;
}

constexpr int EFFECT_SCOPE_FLAG = 0b001;
constexpr int PRESET_SCOPE_FLAG = 0b010;
constexpr int GLOBAL_SCOPE_FLAG = 0b100;

static int definition_scope_mask(const std::string &effect_name)
{
	return
		effect_name.find('.') != std::string::npos ? EFFECT_SCOPE_FLAG :
		effect_name.compare(0, 6, "PRESET") == 0 ? PRESET_SCOPE_FLAG :
		effect_name.compare(0, 6, "GLOBAL") == 0 ? GLOBAL_SCOPE_FLAG :
		EFFECT_SCOPE_FLAG | PRESET_SCOPE_FLAG | GLOBAL_SCOPE_FLAG;
}

// The scopes a mask names, in the order a definition is looked up in
static std::vector<std::string> definition_scopes(const std::string &effect_name, int scope_mask)
{
	std::vector<std::string> scopes;
	if ((scope_mask & EFFECT_SCOPE_FLAG) != 0 && effect_name.find('.') != std::string::npos)
		scopes.push_back(effect_name);
	if ((scope_mask & PRESET_SCOPE_FLAG) != 0)
		scopes.emplace_back();
	if ((scope_mask & GLOBAL_SCOPE_FLAG) != 0)
		scopes.emplace_back("GLOBAL");
	return scopes;
}

auto reshade::runtime::effective_preprocessor_definitions(const std::string &scope) const -> ultra::Definitions
{
	ultra::Definitions definitions;
	if (scope == "GLOBAL")
		definitions = _global_preprocessor_definitions;
	else if (const auto it = _preset_preprocessor_definitions.find(scope); it != _preset_preprocessor_definitions.end())
		definitions = it->second;

	if (const auto it = _runtime_preprocessor_definitions.find(scope); it != _runtime_preprocessor_definitions.end())
	{
		for (const std::pair<std::string, std::string> &definition : it->second)
		{
			std::erase_if(definitions, [&definition](const std::pair<std::string, std::string> &saved) { return saved.first == definition.first; });
			if (!definition.second.empty())
				definitions.push_back(definition);
		}
	}

	return definitions;
}

auto reshade::runtime::find_preprocessor_definition(const std::string &effect_name, const std::string &name, int scope_mask) const -> std::optional<std::string>
{
	for (const std::string &scope : definition_scopes(effect_name, scope_mask))
	{
		const ultra::Definitions definitions = effective_preprocessor_definitions(scope);
		if (const auto it = std::find_if(definitions.cbegin(), definitions.cend(),
				[&name](const std::pair<std::string, std::string> &definition) { return definition.first == name; });
			it != definitions.cend())
			return it->second;
	}

	return std::nullopt;
}

void reshade::runtime::set_preprocessor_definition(const char *name, const char *value)
{
	set_preprocessor_definition_for_effect(nullptr, name, value);
}
void reshade::runtime::set_preprocessor_definition_for_effect(const char *effect_name_in, const char *name, const char *value)
{
	if (name == nullptr)
		return;

	std::string effect_name;
	if (effect_name_in != nullptr)
		effect_name = effect_name_in;

	const int scope_mask = definition_scope_mask(effect_name);
	const std::vector<std::string> scopes = definition_scopes(effect_name, scope_mask);
	const std::string wanted = value != nullptr ? value : std::string();

	const auto defined_in = [this, name](const std::string &scope) -> std::optional<std::string> {
		const ultra::Definitions definitions = effective_preprocessor_definitions(scope);
		const auto it = std::find_if(definitions.cbegin(), definitions.cend(),
			[name](const std::pair<std::string, std::string> &definition) { return definition.first == name; });
		return it != definitions.cend() ? std::optional<std::string>(it->second) : std::nullopt;
	};

	// Set where it is defined (the first scope that has it), else in the narrowest scope named; removed from every scope named
	std::vector<std::string> changed;
	const auto set_in = [this, name, &defined_in, &changed](const std::string &scope, const std::string &new_value) {
		if (defined_in(scope) == (new_value.empty() ? std::nullopt : std::optional<std::string>(new_value)))
			return;

		// Loading workers read them meanwhile
		const std::unique_lock<std::shared_mutex> lock(_reload_mutex);

		ultra::Definitions &definitions = _runtime_preprocessor_definitions[scope];
		std::erase_if(definitions, [name](const std::pair<std::string, std::string> &definition) { return definition.first == name; });
		definitions.emplace_back(name, new_value);
		changed.push_back(scope);
	};

	if (wanted.empty())
	{
		for (const std::string &scope : scopes)
			set_in(scope, std::string());
	}
	else if (const auto it = std::find_if(scopes.cbegin(), scopes.cend(), [&defined_in](const std::string &scope) { return defined_in(scope).has_value(); });
		it != scopes.cend())
	{
		set_in(*it, wanted);
	}
	else if (!scopes.empty())
	{
		set_in(scopes.front(), wanted);
	}

	if (changed.empty())
		return;

	const bool is_effect_only = std::all_of(changed.cbegin(), changed.cend(), [](const std::string &scope) { return scope.find('.') != std::string::npos; });
	reload_effect_next_frame(is_effect_only ? effect_name.c_str() : nullptr);
}
bool reshade::runtime::get_preprocessor_definition(const char *name, char *value, size_t *size) const
{
	return get_preprocessor_definition_for_effect(nullptr, name, value, size);
}
bool reshade::runtime::get_preprocessor_definition_for_effect(const char *effect_name_in, const char *name, char *value, size_t *size) const
{
	std::string effect_name;
	if (effect_name_in != nullptr)
		effect_name = effect_name_in;

	const int scope_mask = definition_scope_mask(effect_name);

	const auto copy_out = [value, size](const std::string &text) {
		if (size == nullptr)
			return;
		if (value == nullptr)
		{
			*size = text.size() + 1;
		}
		else if (*size != 0)
		{
			*size = text.copy(value, *size - 1);
			value[*size] = '\0';
		}
	};

	if (name == nullptr) // Enumerate existing definitions when there is no name to query
	{
		std::vector<std::string> names;
		for (const std::string &scope : definition_scopes(effect_name, scope_mask))
			for (const std::pair<std::string, std::string> &definition : effective_preprocessor_definitions(scope))
				if (std::find(names.cbegin(), names.cend(), definition.first) == names.cend())
					names.push_back(definition.first);

		std::string definitions_string;
		for (const std::string &definition : names)
			definitions_string += definition + '\0';

		copy_out(definitions_string);
		return true; // Just enumerate the definitions so always returns true while the arguments are correct
	}

	if (const std::optional<std::string> found = find_preprocessor_definition(effect_name, name, scope_mask))
	{
		copy_out(*found);
		return true;
	}

	if (size != nullptr)
		*size = 0;
	return false;
}

void reshade::runtime::render_technique(api::effect_technique handle, api::command_list *cmd_list, api::resource_view rtv, api::resource_view rtv_srgb)
{
	const auto tech = reinterpret_cast<technique *>(handle.handle);
	if (tech == nullptr)
		return;

	if (is_loading())
		return; // Skip reload enqueue below when effects are already loading, to avoid enqueing an effect for creation that is already in the process of being created

	if (rtv == 0)
		return;
	if (rtv_srgb == 0)
		rtv_srgb = rtv;

	const api::resource back_buffer_resource = _device->get_resource_from_view(rtv);

	size_t permutation_index = 0;
	if (!_is_in_present_call &&
		// Special case for when add-on passed in the back buffer, which behaves as if this was called from within present, using the default permutation
		back_buffer_resource != get_current_back_buffer())
	{
		const api::resource_desc back_buffer_desc = _device->get_resource_desc(back_buffer_resource);
		if (back_buffer_desc.texture.samples > 1)
			return; // Multisampled render targets are not supported

		api::format color_format = back_buffer_desc.texture.format;
		if (api::format_to_typeless(color_format) == color_format)
			color_format = _device->get_resource_view_desc(rtv).format;

		// Ensure dimensions and format of the effect color resource matches that of the input back buffer resource (so that the copy to the effect color resource succeeds)
		// Never perform an immediate reload here, as the list of techniques must not be modified in case this was called from within 'enumerate_techniques'!
		permutation_index = add_effect_permutation(back_buffer_desc.texture.width, back_buffer_desc.texture.height, color_format, _target_color_space);
		if (permutation_index == std::numeric_limits<size_t>::max())
			return;
	}

	const size_t effect_index = tech->effect_index;

	if (permutation_index >= tech->permutations.size() ||
		(!tech->permutations[permutation_index].created && _effects[effect_index].permutations[permutation_index].cso.empty()))
	{
		if (std::find(_reload_required_effects.begin(), _reload_required_effects.end(), std::make_pair(effect_index, permutation_index)) == _reload_required_effects.end())
			_reload_required_effects.emplace_back(effect_index, permutation_index);
		return;
	}

	// Queue effect file for initialization if it was not fully loaded yet
	if (!tech->permutations[permutation_index].created)
	{
		queue_effect_creation(effect_index, permutation_index);
		return;
	}

	if (!_is_in_present_call)
		capture_state(cmd_list, _app_state);

	invoke_addon_event<addon_event::reshade_begin_effects>(this, cmd_list, rtv, rtv_srgb);

	render_technique(*tech, cmd_list, back_buffer_resource, rtv, rtv_srgb, permutation_index);

	invoke_addon_event<addon_event::reshade_finish_effects>(this, cmd_list, rtv, rtv_srgb);

	if (!_is_in_present_call)
		apply_state(cmd_list, _app_state);
}

bool reshade::runtime::get_effects_state() const
{
	return _effects_enabled;
}
void reshade::runtime::set_effects_state(bool enabled)
{
	_effects_enabled = enabled;
}

// There are no presets: the user's effects are saved on every change, the route's never
void reshade::runtime::save_current_preset() const
{
	log::message(log::level::warning, "An add-on called save_current_preset, which does nothing: there are no presets, the user's effects are saved on every change.");
}
void reshade::runtime::export_current_preset(const char *) const
{
	log::message(log::level::warning, "An add-on called export_current_preset, which does nothing: there are no presets.");
}

void reshade::runtime::get_current_preset_path(char *path, size_t *size) const
{
	log::message(log::level::warning, "An add-on called get_current_preset_path, which gives an empty path: there are no presets.");

	if (size == nullptr)
		return;

	if (path == nullptr)
	{
		*size = 1;
	}
	else if (*size != 0)
	{
		*size = 0;
		path[0] = '\0';
	}
}
void reshade::runtime::set_current_preset_path(const char *)
{
	log::message(log::level::warning, "An add-on called set_current_preset_path, which does nothing: there are no presets.");
}

void reshade::runtime::reorder_techniques(size_t count, const api::effect_technique *techniques)
{
	if (count > _techniques.size())
		return;

	std::vector<size_t> technique_indices(_techniques.size());
	for (size_t i = 0; i < count; ++i)
	{
		const auto tech = reinterpret_cast<const technique *>(techniques[i].handle);
		if (tech == nullptr)
			return;

		technique_indices[i] = tech - _techniques.data();
	}
	for (size_t i = count, k = 0; i < technique_indices.size(); ++i, ++k)
	{
		for (auto beg = technique_indices.cbegin(), end = technique_indices.cbegin() + i; std::find(beg, end, _technique_sorting[k]) != end; ++k)
			continue;

		technique_indices[i] = _technique_sorting[k];
	}

	reorder_techniques(std::move(technique_indices));
}

#if RESHADE_GUI == 0
bool reshade::runtime::open_overlay(bool /*open*/, api::input_source /*source*/)
{
	return false;
}
#endif

void reshade::runtime::set_color_space(api::color_space color_space)
{
	if (color_space == _back_buffer_color_space || color_space == api::color_space::unknown || !_is_initialized)
		return;

	_back_buffer_color_space = color_space;
	_effect_permutations[0].color_space = color_space;

	if (_frame_count != 0) // Do not need to reload effects here if they are already getting reloaded on next present anyway
		reload_effects();
}

void reshade::runtime::reload_effect_next_frame(const char *effect_name)
{
	if (effect_name == nullptr)
	{
		_reload_required_effects = { std::make_pair(std::numeric_limits<size_t>::max(), static_cast<size_t>(0u)) };
		return;
	}

	if (auto it = std::find_if(_effects.cbegin(), _effects.cend(),
			[effect_name = std::filesystem::u8path(effect_name)](const effect &effect) {
				return effect.source_file.filename() == effect_name;
			});
		it != _effects.cend())
	{
		const size_t effect_index = std::distance(_effects.cbegin(), it);

		if (std::find(_reload_required_effects.cbegin(), _reload_required_effects.cend(), std::make_pair(std::numeric_limits<size_t>::max(), static_cast<size_t>(0u))) == _reload_required_effects.cend() &&
			std::find(_reload_required_effects.cbegin(), _reload_required_effects.cend(), std::make_pair(effect_index, static_cast<size_t>(0u))) == _reload_required_effects.cend())
			_reload_required_effects.emplace_back(effect_index, static_cast<size_t>(0u));
	}
}
