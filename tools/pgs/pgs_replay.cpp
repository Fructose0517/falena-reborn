// Offline paraLLEl-GS harness (ROADMAP "GPU renderer plan", tools/pgs/CMakeLists.txt).
//   pgs_replay DUMP.gs OUT_PREFIX [--ss N] [--frames A,B,...] [--every N] [--max N]
// Replays a PCSX2-format GS dump (version 8/9: PCSX2's own dumps, or ours made by
// --gs-record and prefixed with a reference header/state) and writes the scanout of
// the chosen VBlanks to OUT_PREFIX-<n>.ppm (RGB, the scanout's own size, which is the
// internal resolution times the supersampling factor).
#include "context.hpp"
#include "device.hpp"
#include "gs_dump_parser.hpp"
#include "gs_interface.hpp"
#include "gs_renderer.hpp"
#include "gs_util.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

using namespace Vulkan;
using namespace ParallelGS;

static bool writePpm(Device &device, const ImageHandle &image, const std::string &path)
{
	const uint32_t w = image->get_width(), h = image->get_height();
	BufferCreateInfo info = {};
	info.domain = BufferDomain::CachedHost;
	info.size = VkDeviceSize(w) * h * 4;
	info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	auto buffer = device.create_buffer(info);
	auto cmd = device.request_command_buffer();
	cmd->image_barrier(*image, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
	                   VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
	                   VK_ACCESS_2_TRANSFER_READ_BIT);
	cmd->copy_image_to_buffer(*buffer, *image, 0, {}, {w, h, 1}, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1});
	cmd->barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
	             VK_ACCESS_HOST_READ_BIT);
	Fence fence;
	device.submit(cmd, &fence);
	fence->wait();
	const auto *rgba = static_cast<const uint8_t *>(device.map_host_buffer(*buffer, MEMORY_ACCESS_READ_BIT));
	FILE *f = std::fopen(path.c_str(), "wb");
	if (!f)
		return false;
	std::fprintf(f, "P6\n%u %u\n255\n", w, h);
	std::vector<uint8_t> row(size_t(w) * 3);
	for (uint32_t y = 0; y < h; y++)
	{
		for (uint32_t x = 0; x < w; x++)
			for (int c = 0; c < 3; c++)
				row[x * 3 + c] = rgba[(size_t(y) * w + x) * 4 + c];
		std::fwrite(row.data(), 1, row.size(), f);
	}
	std::fclose(f);
	device.unmap_host_buffer(*buffer, MEMORY_ACCESS_READ_BIT);
	return true;
}

int main(int argc, char **argv)
{
	if (argc < 3)
	{
		std::fprintf(stderr, "usage: pgs_replay DUMP.gs OUT_PREFIX [--ss N] [--frames A,B,...] [--every N] [--max N]\n");
		return 2;
	}
	GSOptions opts = {};
	std::set<unsigned> frames;
	unsigned every = 0, maxFrames = ~0u;
	// --raw: read the records ourselves (dumps from runtime/suikoden5_pgs.cpp), with
	// --upto N (stop after N transfers), --fb FBP,FBW (write the frame buffer being drawn,
	// PSMCT32, from VRAM, at the end), --prmodecont (set PRMODECONT=1 after the state).
	bool raw = false, prmodecont = false;
	long upto = -1;
	uint32_t fbp = 0, fbw = 10;
	bool fb = false;
	for (int i = 3; i < argc; i++)
	{
		std::string a = argv[i];
		if (a == "--ss" && i + 1 < argc)
			opts.super_sampling = SuperSampling(std::atoi(argv[++i]));
		else if (a == "--raw")
			raw = true;
		else if (a == "--prmodecont")
			prmodecont = true;
		else if (a == "--upto" && i + 1 < argc)
			upto = std::atol(argv[++i]);
		else if (a == "--fb" && i + 1 < argc)
		{
			fb = true;
			std::sscanf(argv[++i], "%x,%u", &fbp, &fbw);
		}
		else if (a == "--every" && i + 1 < argc)
			every = unsigned(std::atoi(argv[++i]));
		else if (a == "--max" && i + 1 < argc)
			maxFrames = unsigned(std::atoi(argv[++i]));
		else if (a == "--frames" && i + 1 < argc)
		{
			std::string list = argv[++i];
			size_t p = 0;
			while (p < list.size())
			{
				size_t q = list.find(',', p);
				frames.insert(unsigned(std::atoi(list.substr(p, q - p).c_str())));
				p = q == std::string::npos ? list.size() : q + 1;
			}
		}
	}

	if (!Context::init_loader(nullptr))
		return 1;
	Context ctx;
	ctx.set_num_thread_indices(1);
	if (!ctx.init_instance_and_device(nullptr, 0, nullptr, 0, CONTEXT_CREATION_ENABLE_PUSH_DESCRIPTOR_BIT))
		return 1;
	Device device;
	device.set_context(ctx);
	device.init_frame_contexts(4);
	std::fprintf(stderr, "[PGS] device: %s\n", device.get_gpu_properties().deviceName);

	GSInterface iface;
	if (!iface.init(&device, opts))
		return 1;
	GSDumpParser parser;
	if (!parser.open(argv[1], 4 * 1024 * 1024, &iface))
	{
		std::fprintf(stderr, "[PGS] cannot open %s\n", argv[1]);
		return 1;
	}

	{
		const auto &priv = iface.get_priv_register_state();
		std::fprintf(stderr, "[PGS] dump priv: pmode=%llx smode1=%llx smode2=%llx dispfb1=%llx display1=%llx dispfb2=%llx display2=%llx\n",
		             (unsigned long long)priv.qwords_lo[0], (unsigned long long)priv.qwords_lo[2], (unsigned long long)priv.qwords_lo[4],
		             (unsigned long long)priv.qwords_lo[14], (unsigned long long)priv.qwords_lo[16], (unsigned long long)priv.qwords_lo[18],
		             (unsigned long long)priv.qwords_lo[20]);
	}
	if (prmodecont)
		iface.write_register(RegisterAddr::PRMODECONT, uint64_t(1));
	if (raw)
	{
		FILE *f = std::fopen(argv[1], "rb");
		uint32_t head[3];
		std::fread(head, 4, 3, f); // crc, header size, header.version...
		uint32_t hsize = head[1];
		std::fseek(f, 8, SEEK_SET);
		uint32_t version = 0, stateSize = 0;
		std::fread(&version, 4, 1, f);
		std::fread(&stateSize, 4, 1, f);
		std::fseek(f, long(8 + hsize + stateSize + sizeof(PrivRegisterState)), SEEK_SET);
		std::vector<uint8_t> buf;
		long transfers = 0;
		unsigned vblank = 0;
		for (;;)
		{
			int type = std::fgetc(f);
			if (type == EOF)
				break;
			if (type == 0)
			{
				int path = std::fgetc(f);
				uint32_t size = 0;
				std::fread(&size, 4, 1, f);
				buf.resize(size);
				std::fread(buf.data(), 1, size, f);
				if (upto >= 0 && transfers >= upto)
					break;
				iface.gif_transfer(uint32_t(path), buf.data(), size);
				transfers++;
			}
			else if (type == 3)
				std::fread(&iface.get_priv_register_state(), 1, sizeof(PrivRegisterState), f);
			else if (type == 1)
			{
				VSyncInfo info = {};
				info.phase = uint32_t(std::fgetc(f));
				info.dst_layout = VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL;
				info.dst_stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
				info.dst_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
				info.force_progressive = true;
				info.anti_blur = true;
				info.adapt_to_internal_horizontal_resolution = true;
				iface.flush();
				ScanoutResult result = iface.vsync(info);
				if (result.image && (frames.count(vblank) || (every && vblank % every == 0)))
					writePpm(device, result.image, std::string(argv[2]) + "-v" + std::to_string(vblank) + ".ppm");
				vblank++;
				device.next_frame_context();
			}
			else
			{
				std::fprintf(stderr, "[PGS] bad record %d\n", type);
				break;
			}
		}
		std::fclose(f);
		std::fprintf(stderr, "[PGS] raw: %ld transfers, %u vblanks\n", transfers, vblank);
		if (fb)
		{
			iface.flush();
			device.wait_idle();
			constexpr uint32_t kVram = 4u * 1024u * 1024u;
			const void *vram = iface.map_vram_read(0, kVram);
			std::vector<uint32_t> pixels(640u * 448u);
			vram_readback<PSMCT32>(pixels.data(), vram, fbp * 32u, fbw, 0, 0, 640, 448, kVram - 1u);
			const std::string path = std::string(argv[2]) + "-fb.ppm";
			FILE *o = std::fopen(path.c_str(), "wb");
			std::fprintf(o, "P6\n640 448\n255\n");
			for (uint32_t px : pixels)
			{
				const uint8_t rgb[3] = {uint8_t(px), uint8_t(px >> 8), uint8_t(px >> 16)};
				std::fwrite(rgb, 1, 3, o);
			}
			std::fclose(o);
			std::fprintf(stderr, "[PGS] frame buffer %x (FBW %u) -> %s\n", fbp, fbw, path.c_str());
		}
		return 0;
	}
	const auto start = std::chrono::steady_clock::now();
	unsigned vblank = 0, written = 0;
	bool more = true;
	while (more && vblank < maxFrames)
	{
		more = parser.iterate_until_vsync(opts.super_sampling != SuperSampling::X1, false);
		ScanoutResult result = parser.consume_vsync_result();
		if (result.image && (frames.count(vblank) || (every && vblank % every == 0)))
		{
			const std::string path = std::string(argv[2]) + "-" + std::to_string(vblank) + ".ppm";
			if (writePpm(device, result.image, path))
			{
				written++;
				std::fprintf(stderr, "[PGS] vblank %u -> %s (%ux%u, internal %ux%u)\n", vblank, path.c_str(),
				             result.image->get_width(), result.image->get_height(), result.internal_width,
				             result.internal_height);
			}
		}
		vblank++;
		device.next_frame_context();
	}
	const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	std::fprintf(stderr, "[PGS] %u vblanks, %u frames written, %.3f s (%.2f ms per vblank)\n", vblank, written,
	             seconds, 1e3 * seconds / std::max(1u, vblank));
	return 0;
}
