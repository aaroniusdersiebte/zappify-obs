/*
Zappify Sources for OBS
Copyright (C) 2026 Aaronius

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

// Connection to the Zappify app and texture import.
//
// Zappify (named pipe server) renders every module into an offscreen window and announces
// each new picture as {t:"frame", layer, seq, handle}. `handle` is an NT handle of a shared
// D3D11 texture inside the Zappify process. The plugin duplicates it, copies the picture on
// the GPU into its own texture and answers {t:"release", seqs:[...]} once the GPU is done.
// All messages are one JSON object per line.

#include "layer-hub.h"

#include <plugin-support.h>
#include <util/threading.h>

#include <windows.h>
#include <d3d11_1.h>
#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>

using Microsoft::WRL::ComPtr;

static const wchar_t *PIPE_NAME = L"\\\\.\\pipe\\zappify-obs-sources";
static const int PROTOCOL = 1;
static const size_t MAX_LINE = 1024 * 1024;
static const DWORD RETRY_MS = 1000;
static const DWORD BUSY_RETRY_MS = 10000; // Zappify serves another OBS or hangs up without a word

uint32_t LayerFrame::width() const
{
	return (uint32_t)std::max(1l, std::lround((double)w * cw));
}
uint32_t LayerFrame::height() const
{
	return (uint32_t)std::max(1l, std::lround((double)h * ch));
}

struct Layer {
	std::string key;
	int refs = 0;
	int showing = 0;
	bool has_pending = false;
	uint64_t pending_seq = 0;
	uint64_t pending_handle = 0;
	bool clear = false;
	LayerFrame frame;
	// Graphics thread only
	gs_texture_t *tex = nullptr;
	uint32_t tex_w = 0, tex_h = 0;
	gs_color_format tex_fmt = GS_UNKNOWN;
	bool has_picture = false;
};

namespace {

// Lock order: OBS graphics context first, then `mtx`.
std::mutex mtx;
std::map<std::string, LayerRef> layers;
std::map<std::string, LayerFrame> known_frames;
std::vector<LayerRef> garbage;
std::vector<CatalogEntry> modules;
std::vector<std::string> outbox;
std::vector<uint64_t> to_release;
HANDLE app_process = nullptr;
std::string outline; // layer key whose frame is shown while placing it

std::atomic<bool> is_connected{false}; // pipe open, we may write
std::atomic<bool> is_accepted{false};  // Zappify answered, this OBS is served
std::atomic<bool> is_busy{false};      // Zappify already serves another OBS
std::atomic<bool> reset_layers{false};
HANDLE stop_event = nullptr;
HANDLE wake_event = nullptr;
std::thread worker;

struct InFlight {
	ComPtr<ID3D11Query> query;
	std::vector<uint64_t> seqs;
};
// Tick callback only
std::vector<InFlight> in_flight;
ID3D11Device *last_device = nullptr;
std::string last_error;
// Pipe thread only
ULONG server_pid = 0;
bool rejected = false;

void queue_line(std::string line)
{
	if (!is_connected)
		return;
	line += '\n';
	{
		std::lock_guard<std::mutex> l(mtx);
		if (outbox.size() > 4096)
			return;
		outbox.push_back(std::move(line));
	}
	SetEvent(wake_event);
}

void queue_msg(obs_data_t *msg)
{
	const char *json = obs_data_get_json(msg);
	if (json)
		queue_line(json);
}

void send_layers()
{
	obs_data_t *m = obs_data_create();
	obs_data_array_t *all = obs_data_array_create();
	{
		std::lock_guard<std::mutex> l(mtx);
		for (const auto &kv : layers) {
			obs_data_t *o = obs_data_create();
			obs_data_set_string(o, "key", kv.first.c_str());
			obs_data_set_bool(o, "showing", kv.second->showing > 0);
			obs_data_array_push_back(all, o);
			obs_data_release(o);
		}
	}
	obs_data_set_string(m, "t", "layers");
	obs_data_set_array(m, "layers", all);
	queue_msg(m);
	obs_data_array_release(all);
	obs_data_release(m);
}

void send_type(const char *type)
{
	obs_data_t *m = obs_data_create();
	obs_data_set_string(m, "t", type);
	queue_msg(m);
	obs_data_release(m);
}

void report_error(const char *code, HRESULT hr)
{
	if (last_error == code)
		return;
	last_error = code;
	obs_log(LOG_WARNING, "picture transfer failed: %s (0x%08lX)", code, (unsigned long)hr);
	obs_data_t *m = obs_data_create();
	obs_data_set_string(m, "t", "error");
	obs_data_set_string(m, "code", code);
	obs_data_set_int(m, "hr", (long long)(uint32_t)hr);
	queue_msg(m);
	obs_data_release(m);
}

// ---------- Graphics ----------

gs_color_format format_of(DXGI_FORMAT f)
{
	switch (f) {
	case DXGI_FORMAT_B8G8R8A8_TYPELESS:
	case DXGI_FORMAT_B8G8R8A8_UNORM:
	case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		return GS_BGRA;
	case DXGI_FORMAT_R8G8B8A8_TYPELESS:
	case DXGI_FORMAT_R8G8B8A8_UNORM:
	case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
		return GS_RGBA;
	default:
		return GS_UNKNOWN;
	}
}

bool import_picture(ID3D11Device *device, ID3D11DeviceContext *ctx, HANDLE process, Layer &layer, uint64_t handle)
{
	HANDLE local = nullptr;
	// Window already closed: the handle is gone, simply skip this picture
	if (!DuplicateHandle(process, (HANDLE)(uintptr_t)handle, GetCurrentProcess(), &local, 0, FALSE,
			     DUPLICATE_SAME_ACCESS))
		return false;
	ComPtr<ID3D11Device1> device1;
	ComPtr<ID3D11Texture2D> src;
	HRESULT hr = device->QueryInterface(IID_PPV_ARGS(&device1));
	if (SUCCEEDED(hr))
		hr = device1->OpenSharedResource1(local, IID_PPV_ARGS(&src));
	CloseHandle(local);
	if (FAILED(hr)) {
		report_error("open_texture", hr);
		return false;
	}
	D3D11_TEXTURE2D_DESC desc;
	src->GetDesc(&desc);
	const gs_color_format fmt = format_of(desc.Format);
	if (fmt == GS_UNKNOWN) {
		report_error("format", (HRESULT)desc.Format);
		return false;
	}
	if (!layer.tex || layer.tex_w != desc.Width || layer.tex_h != desc.Height || layer.tex_fmt != fmt) {
		gs_texture_destroy(layer.tex);
		layer.tex = gs_texture_create(desc.Width, desc.Height, fmt, 1, nullptr, 0);
		layer.tex_w = desc.Width;
		layer.tex_h = desc.Height;
		layer.tex_fmt = fmt;
	}
	auto *dst = layer.tex ? static_cast<ID3D11Texture2D *>(gs_texture_get_obj(layer.tex)) : nullptr;
	if (!dst) {
		report_error("create_texture", E_FAIL);
		return false;
	}
	ctx->CopyResource(dst, src.Get());
	layer.has_picture = true;
	return true;
}

void poll_in_flight(ID3D11DeviceContext *ctx, std::vector<uint64_t> &done)
{
	for (auto it = in_flight.begin(); it != in_flight.end();) {
		BOOL ready = FALSE;
		const HRESULT hr = ctx->GetData(it->query.Get(), &ready, sizeof(ready), D3D11_ASYNC_GETDATA_DONOTFLUSH);
		if (hr == S_FALSE) {
			++it;
			continue;
		}
		done.insert(done.end(), it->seqs.begin(), it->seqs.end());
		it = in_flight.erase(it);
	}
}

void tick(void *, float)
{
	struct Job {
		LayerRef layer;
		uint64_t seq;
		uint64_t handle;
	};
	std::vector<Job> jobs;
	std::vector<LayerRef> trash;
	std::vector<LayerRef> blank;
	std::vector<uint64_t> done;
	HANDLE process = nullptr;
	const bool reset = reset_layers.exchange(false);
	{
		std::lock_guard<std::mutex> l(mtx);
		trash.swap(garbage);
		done.swap(to_release);
		for (auto &kv : layers) {
			Layer &la = *kv.second;
			if (la.clear || reset) {
				la.clear = false;
				blank.push_back(kv.second);
			}
			if (la.has_pending) {
				la.has_pending = false;
				jobs.push_back({kv.second, la.pending_seq, la.pending_handle});
			}
		}
		if (!jobs.empty() && app_process)
			DuplicateHandle(GetCurrentProcess(), app_process, GetCurrentProcess(), &process, 0, FALSE,
					DUPLICATE_SAME_ACCESS);
	}
	bool resync = false;
	if (!jobs.empty() || !trash.empty() || !blank.empty() || !in_flight.empty()) {
		obs_enter_graphics();
		for (auto &g : trash) {
			gs_texture_destroy(g->tex);
			g->tex = nullptr;
			g->has_picture = false;
		}
		for (auto &b : blank)
			b->has_picture = false;
		const bool d3d11 = gs_get_device_type() == GS_DEVICE_DIRECT3D_11;
		auto *device = d3d11 ? static_cast<ID3D11Device *>(gs_get_device_obj()) : nullptr;
		if (!device) {
			if (!jobs.empty())
				report_error("renderer", E_NOTIMPL);
			for (auto &j : jobs)
				done.push_back(j.seq);
		} else {
			ComPtr<ID3D11DeviceContext> ctx;
			device->GetImmediateContext(&ctx);
			if (device != last_device) {
				// Device was rebuilt: old queries are void, pictures are lost
				for (auto &f : in_flight)
					done.insert(done.end(), f.seqs.begin(), f.seqs.end());
				in_flight.clear();
				resync = last_device != nullptr;
				last_device = device;
			}
			poll_in_flight(ctx.Get(), done);
			InFlight batch;
			for (auto &j : jobs) {
				if (process && import_picture(device, ctx.Get(), process, *j.layer, j.handle))
					batch.seqs.push_back(j.seq);
				else
					done.push_back(j.seq);
			}
			if (!batch.seqs.empty()) {
				last_error.clear();
				D3D11_QUERY_DESC qd = {D3D11_QUERY_EVENT, 0};
				if (SUCCEEDED(device->CreateQuery(&qd, &batch.query))) {
					ctx->End(batch.query.Get());
					ctx->Flush();
					in_flight.push_back(std::move(batch));
				} else {
					ctx->Flush();
					done.insert(done.end(), batch.seqs.begin(), batch.seqs.end());
				}
			}
		}
		obs_leave_graphics();
	}
	if (process)
		CloseHandle(process);
	if (!done.empty()) {
		std::string line = "{\"t\":\"release\",\"seqs\":[";
		for (size_t i = 0; i < done.size(); i++) {
			if (i)
				line += ',';
			line += std::to_string(done[i]);
		}
		line += "]}";
		queue_line(std::move(line));
	}
	if (resync)
		send_type("resync");
}

// ---------- Messages from Zappify ----------

LayerFrame read_frame(obs_data_t *o)
{
	LayerFrame f;
	f.x = std::clamp((float)obs_data_get_double(o, "x"), 0.f, 1.f);
	f.y = std::clamp((float)obs_data_get_double(o, "y"), 0.f, 1.f);
	f.w = std::clamp((float)obs_data_get_double(o, "w"), 0.001f, 1.f - std::min(f.x, 0.999f));
	f.h = std::clamp((float)obs_data_get_double(o, "h"), 0.001f, 1.f - std::min(f.y, 0.999f));
	f.cw = (uint32_t)std::clamp<long long>(obs_data_get_int(o, "cw"), 16, 16384);
	f.ch = (uint32_t)std::clamp<long long>(obs_data_get_int(o, "ch"), 16, 16384);
	f.valid = true;
	return f;
}

void handle_line(const std::string &line)
{
	obs_data_t *m = obs_data_create_from_json(line.c_str());
	if (!m)
		return;
	const std::string type = obs_data_get_string(m, "t");
	const std::string key = obs_data_get_string(m, "layer");
	if (type == "busy") {
		rejected = true;
	} else if (!type.empty() && !is_accepted) {
		is_accepted = true;
		is_busy = false;
		obs_log(LOG_INFO, "connected to Zappify (pid %lu)", server_pid);
	}
	if (type == "frame") {
		const uint64_t seq = (uint64_t)obs_data_get_int(m, "seq");
		const uint64_t handle = _strtoui64(obs_data_get_string(m, "handle"), nullptr, 16);
		std::lock_guard<std::mutex> l(mtx);
		auto it = layers.find(key);
		if (it == layers.end() || !handle) {
			to_release.push_back(seq);
		} else {
			Layer &la = *it->second;
			if (la.has_pending)
				to_release.push_back(la.pending_seq);
			la.has_pending = true;
			la.pending_seq = seq;
			la.pending_handle = handle;
			la.clear = false;
		}
	} else if (type == "crop") {
		const LayerFrame f = read_frame(m);
		std::lock_guard<std::mutex> l(mtx);
		known_frames[key] = f;
		auto it = layers.find(key);
		if (it != layers.end())
			it->second->frame = f;
	} else if (type == "clear") {
		std::lock_guard<std::mutex> l(mtx);
		auto it = layers.find(key);
		if (it != layers.end()) {
			it->second->clear = true;
			if (it->second->has_pending) {
				it->second->has_pending = false;
				to_release.push_back(it->second->pending_seq);
			}
		}
	} else if (type == "catalog") {
		std::vector<CatalogEntry> list;
		obs_data_array_t *arr = obs_data_get_array(m, "modules");
		const size_t n = obs_data_array_count(arr);
		for (size_t i = 0; i < n; i++) {
			obs_data_t *o = obs_data_array_item(arr, i);
			list.push_back({obs_data_get_string(o, "key"), obs_data_get_string(o, "name")});
			obs_data_release(o);
		}
		obs_data_array_release(arr);
		std::lock_guard<std::mutex> l(mtx);
		modules.swap(list);
	} else if (type == "outline") {
		std::lock_guard<std::mutex> l(mtx);
		outline = obs_data_get_string(m, "layer");
	}
	obs_data_release(m);
}

// ---------- Pipe thread ----------

void send_hello()
{
	std::string adapter;
	LUID luid = {};
	obs_enter_graphics();
	const int device_type = gs_get_device_type();
	if (device_type == GS_DEVICE_DIRECT3D_11) {
		auto *device = static_cast<ID3D11Device *>(gs_get_device_obj());
		ComPtr<IDXGIDevice> dxgi;
		ComPtr<IDXGIAdapter> ad;
		DXGI_ADAPTER_DESC desc = {};
		if (device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) &&
		    SUCCEEDED(dxgi->GetAdapter(&ad)) && SUCCEEDED(ad->GetDesc(&desc))) {
			char name[256] = {};
			WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr, nullptr);
			adapter = name;
			luid = desc.AdapterLuid;
		}
	}
	obs_leave_graphics();
	char id[32];
	snprintf(id, sizeof(id), "%08lx:%08lx", (unsigned long)luid.HighPart, (unsigned long)luid.LowPart);
	obs_data_t *m = obs_data_create();
	obs_data_set_string(m, "t", "hello");
	obs_data_set_int(m, "protocol", PROTOCOL);
	obs_data_set_string(m, "version", PLUGIN_VERSION);
	obs_data_set_string(m, "obs", obs_get_version_string());
	obs_data_set_int(m, "pid", GetCurrentProcessId());
	obs_data_set_string(m, "adapter", adapter.c_str());
	obs_data_set_string(m, "luid", id);
	obs_data_set_bool(m, "d3d11", device_type == GS_DEVICE_DIRECT3D_11);
	queue_msg(m);
	obs_data_release(m);
}

bool write_all(HANDLE pipe, const std::string &data, OVERLAPPED &ov)
{
	size_t off = 0;
	while (off < data.size()) {
		ResetEvent(ov.hEvent);
		DWORD n = 0;
		if (!WriteFile(pipe, data.data() + off, (DWORD)(data.size() - off), nullptr, &ov)) {
			if (GetLastError() != ERROR_IO_PENDING)
				return false;
			HANDLE w[2] = {stop_event, ov.hEvent};
			if (WaitForMultipleObjects(2, w, FALSE, 5000) != WAIT_OBJECT_0 + 1) {
				CancelIoEx(pipe, &ov);
				GetOverlappedResult(pipe, &ov, &n, TRUE);
				return false;
			}
		}
		if (!GetOverlappedResult(pipe, &ov, &n, TRUE) || !n)
			return false;
		off += n;
	}
	return true;
}

void session(HANDLE pipe)
{
	OVERLAPPED rd = {}, wr = {};
	rd.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	wr.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	std::vector<char> buf(64 * 1024);
	std::string acc;
	bool reading = false;
	send_hello();
	send_layers();
	for (;;) {
		if (!reading) {
			ResetEvent(rd.hEvent);
			if (!ReadFile(pipe, buf.data(), (DWORD)buf.size(), nullptr, &rd) &&
			    GetLastError() != ERROR_IO_PENDING)
				break;
			reading = true;
		}
		HANDLE w[3] = {stop_event, rd.hEvent, wake_event};
		const DWORD r = WaitForMultipleObjects(3, w, FALSE, INFINITE);
		if (r == WAIT_OBJECT_0 + 1) {
			DWORD n = 0;
			reading = false;
			if (!GetOverlappedResult(pipe, &rd, &n, TRUE) || !n)
				break;
			acc.append(buf.data(), n);
			size_t start = 0, nl;
			while ((nl = acc.find('\n', start)) != std::string::npos) {
				handle_line(acc.substr(start, nl - start));
				start = nl + 1;
			}
			acc.erase(0, start);
			if (rejected)
				break;
			if (acc.size() > MAX_LINE)
				break;
		} else if (r == WAIT_OBJECT_0 + 2) {
			std::vector<std::string> out;
			{
				std::lock_guard<std::mutex> l(mtx);
				out.swap(outbox);
			}
			std::string all;
			for (const auto &s : out)
				all += s;
			if (!all.empty() && !write_all(pipe, all, wr))
				break;
		} else {
			break; // stop
		}
	}
	if (reading) {
		DWORD n = 0;
		CancelIoEx(pipe, &rd);
		GetOverlappedResult(pipe, &rd, &n, TRUE);
	}
	CloseHandle(rd.hEvent);
	CloseHandle(wr.hEvent);
}

void run()
{
	os_set_thread_name("zappify-sources");
	bool silent_logged = false;
	while (WaitForSingleObject(stop_event, 0) == WAIT_TIMEOUT) {
		// SECURITY_IDENTIFICATION: the server must not act in the name of OBS
		HANDLE pipe = CreateFileW(PIPE_NAME, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
					  FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
					  nullptr);
		if (pipe == INVALID_HANDLE_VALUE) {
			// Zappify is not running (any more); "all instances busy" says nothing about that
			if (GetLastError() == ERROR_FILE_NOT_FOUND)
				is_busy = false;
			WaitForSingleObject(stop_event, RETRY_MS);
			continue;
		}
		ULONG pid = 0;
		GetNamedPipeServerProcessId(pipe, &pid);
		HANDLE proc = pid ? OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid) : nullptr;
		const DWORD open_error = proc ? 0 : GetLastError();
		{
			std::lock_guard<std::mutex> l(mtx);
			outbox.clear();
			to_release.clear();
			app_process = proc;
		}
		server_pid = pid;
		rejected = false;
		is_connected = true;
		if (!proc) {
			obs_data_t *m = obs_data_create();
			obs_data_set_string(m, "t", "error");
			obs_data_set_string(m, "code", "open_process");
			obs_data_set_int(m, "hr", open_error);
			queue_msg(m);
			obs_data_release(m);
		}
		session(pipe);
		const bool served = is_accepted.exchange(false);
		is_connected = false;
		{
			std::lock_guard<std::mutex> l(mtx);
			for (auto &kv : layers)
				kv.second->has_pending = false;
			outline.clear();
			app_process = nullptr;
		}
		// Zappify is gone: never leave a frozen alert on stream
		if (served)
			reset_layers = true;
		if (proc)
			CloseHandle(proc);
		CloseHandle(pipe);
		if (served) {
			silent_logged = false;
			obs_log(LOG_INFO, "disconnected from Zappify");
		} else if (rejected) {
			if (!is_busy.exchange(true))
				obs_log(LOG_WARNING, "Zappify is already connected to another OBS, waiting for it");
		} else if (!silent_logged && WaitForSingleObject(stop_event, 0) == WAIT_TIMEOUT) {
			silent_logged = true;
			obs_log(LOG_WARNING, "Zappify closed the connection without answering, retrying");
		}
		WaitForSingleObject(stop_event, served ? RETRY_MS : BUSY_RETRY_MS);
	}
}

void draw_outline(uint32_t cx, uint32_t cy)
{
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
	vec4 fill, line;
	vec4_set(&fill, 0.55f, 0.36f, 0.96f, 0.22f);
	vec4_set(&line, 0.55f, 0.36f, 0.96f, 1.0f);
	const uint32_t t = 3;
	gs_effect_set_vec4(color, &fill);
	while (gs_effect_loop(solid, "Solid"))
		gs_draw_sprite(nullptr, 0, cx, cy);
	if (cx <= 2 * t || cy <= 2 * t)
		return;
	const uint32_t rect[4][4] = {{0, 0, cx, t}, {0, cy - t, cx, t}, {0, 0, t, cy}, {cx - t, 0, t, cy}};
	gs_effect_set_vec4(color, &line);
	for (const auto &r : rect) {
		gs_matrix_push();
		gs_matrix_translate3f((float)r[0], (float)r[1], 0.f);
		while (gs_effect_loop(solid, "Solid"))
			gs_draw_sprite(nullptr, 0, r[2], r[3]);
		gs_matrix_pop();
	}
}

} // namespace

namespace hub {

void start()
{
	stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	obs_add_tick_callback(tick, nullptr);
	worker = std::thread(run);
}

void stop()
{
	SetEvent(stop_event);
	if (worker.joinable())
		worker.join();
	obs_remove_tick_callback(tick, nullptr);
	obs_enter_graphics();
	in_flight.clear();
	for (auto &g : garbage)
		gs_texture_destroy(g->tex);
	for (auto &kv : layers)
		gs_texture_destroy(kv.second->tex);
	obs_leave_graphics();
	garbage.clear();
	layers.clear();
	CloseHandle(stop_event);
	CloseHandle(wake_event);
}

LayerRef acquire(const std::string &key)
{
	LayerRef ref;
	{
		std::lock_guard<std::mutex> l(mtx);
		LayerRef &slot = layers[key];
		if (!slot) {
			slot = std::make_shared<Layer>();
			slot->key = key;
			auto it = known_frames.find(key);
			if (it != known_frames.end())
				slot->frame = it->second;
		}
		slot->refs++;
		ref = slot;
	}
	send_layers();
	return ref;
}

void release(const LayerRef &layer)
{
	{
		std::lock_guard<std::mutex> l(mtx);
		if (--layer->refs > 0)
			return;
		if (layer->has_pending) {
			layer->has_pending = false;
			to_release.push_back(layer->pending_seq);
		}
		layers.erase(layer->key);
		garbage.push_back(layer);
	}
	send_layers();
}

void set_showing(const LayerRef &layer, bool showing)
{
	bool changed;
	{
		std::lock_guard<std::mutex> l(mtx);
		const bool before = layer->showing > 0;
		layer->showing = std::max(0, layer->showing + (showing ? 1 : -1));
		changed = before != (layer->showing > 0);
	}
	if (changed)
		send_layers();
}

LayerFrame frame(const LayerRef &layer)
{
	if (!layer)
		return {};
	std::lock_guard<std::mutex> l(mtx);
	return layer->frame;
}

void draw(const LayerRef &layer)
{
	LayerFrame f;
	bool show_outline;
	{
		std::lock_guard<std::mutex> l(mtx);
		f = layer->frame;
		show_outline = !outline.empty() && outline == layer->key;
	}
	if (!f.valid)
		return;
	const uint32_t cx = f.width();
	const uint32_t cy = f.height();
	const bool srgb = gs_set_linear_srgb(false);
	const bool fb_srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(false);
	if (show_outline) {
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA);
		draw_outline(cx, cy);
		gs_blend_state_pop();
	}
	if (layer->has_picture && layer->tex) {
		// The page may be rendered larger/smaller than the canvas while the size is changing
		const uint32_t sx = (uint32_t)std::lround((double)f.x * layer->tex_w);
		const uint32_t sy = (uint32_t)std::lround((double)f.y * layer->tex_h);
		const uint32_t sw = std::max(1u, std::min((uint32_t)std::lround((double)f.w * layer->tex_w),
							  layer->tex_w - std::min(sx, layer->tex_w - 1)));
		const uint32_t sh = std::max(1u, std::min((uint32_t)std::lround((double)f.h * layer->tex_h),
							  layer->tex_h - std::min(sy, layer->tex_h - 1)));
		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), layer->tex);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA); // premultiplied
		gs_matrix_push();
		gs_matrix_scale3f((float)cx / (float)sw, (float)cy / (float)sh, 1.f);
		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite_subregion(layer->tex, 0, sx, sy, sw, sh);
		gs_matrix_pop();
		gs_blend_state_pop();
	}
	gs_enable_framebuffer_srgb(fb_srgb);
	gs_set_linear_srgb(srgb);
}

std::vector<CatalogEntry> catalog()
{
	std::lock_guard<std::mutex> l(mtx);
	return modules;
}

bool connected()
{
	return is_accepted;
}

bool busy()
{
	return is_busy;
}

void send(obs_data_t *msg)
{
	queue_msg(msg);
}

} // namespace hub
