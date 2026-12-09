#pragma once

#if defined(__linux__) || defined(__ANDROID__)
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sched.h>
#include <unistd.h>
#include <vector>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <algorithm>
#include <vector>
#endif

namespace ThreadAffinity
{
	enum class Role
	{
		EePrime,   //Main PS2VM EE thread: pin to highest-clock core(s) on heterogeneous SoCs
		BigWorker, //Generic big-core worker
		Vu1Worker, //VU1/GIF worker: lower half of non-prime big cores so it never preempts GS Thread
		GsWorker,  //GS Vulkan thread: upper half of non-prime big cores so it never preempts VU1/GIF Thread
	};

#if defined(__linux__) || defined(__ANDROID__)
	namespace Detail
	{
		inline int ReadSysfsInt(const char* path, int fallback)
		{
			FILE* f = fopen(path, "r");
			if(!f) return fallback;
			int val = fallback;
			if(fscanf(f, "%d", &val) != 1) val = fallback;
			fclose(f);
			return val;
		}

		inline void ParseCpuList(const char* str, long ncpu, std::vector<int>& outCpus)
		{
			const char* p = str;
			while(*p)
			{
				while(*p == ',' || *p == ' ' || *p == '\t' || *p == '\n') p++;
				if(!*p) break;
				int a = 0;
				int consumed = 0;
				if(sscanf(p, "%d%n", &a, &consumed) != 1 || consumed <= 0) break;
				p += consumed;
				int b = a;
				if(*p == '-')
				{
					p++;
					int consumedB = 0;
					if(sscanf(p, "%d%n", &b, &consumedB) == 1 && consumedB > 0)
					{
						p += consumedB;
					}
				}
				for(int c = a; c <= b; c++)
				{
					if(c >= 0 && c < ncpu)
					{
						outCpus.push_back(c);
					}
				}
			}
		}
	}
#endif

	inline void ApplyCurrentThread(Role role)
	{
#if defined(__linux__) || defined(__ANDROID__)
		struct Topology
		{
			bool active = false;
			cpu_set_t primeSet;
			cpu_set_t bigWorkerSet;
			cpu_set_t vu1WorkerSet;
			cpu_set_t gsWorkerSet;
		};
		static const Topology topo = []() {
			Topology t;
			CPU_ZERO(&t.primeSet);
			CPU_ZERO(&t.bigWorkerSet);
			CPU_ZERO(&t.vu1WorkerSet);
			CPU_ZERO(&t.gsWorkerSet);

			long ncpu = sysconf(_SC_NPROCESSORS_CONF);
			if(ncpu <= 1) return t;
			if(ncpu > CPU_SETSIZE) ncpu = CPU_SETSIZE;

			std::vector<long> maxFreq(static_cast<size_t>(ncpu), 0);
			long globalMax = 0;
			long globalMin = 0;
			int validCount = 0;
			std::vector<long> distinctFreqs;
			for(long c = 0; c < ncpu; c++)
			{
				char path[128];
				snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%ld/cpufreq/cpuinfo_max_freq", c);
				FILE* f = fopen(path, "r");
				if(!f) continue;
				long freq = 0;
				if(fscanf(f, "%ld", &freq) == 1 && freq > 0)
				{
					maxFreq[static_cast<size_t>(c)] = freq;
					if(validCount == 0 || freq > globalMax) globalMax = freq;
					if(validCount == 0 || freq < globalMin) globalMin = freq;
					validCount++;
					if(std::find(distinctFreqs.begin(), distinctFreqs.end(), freq) == distinctFreqs.end())
					{
						distinctFreqs.push_back(freq);
					}
				}
				fclose(f);
			}

			if(validCount >= 2 && globalMax > globalMin)
			{
				std::vector<int> primeCores;
				std::vector<int> workerPoolCores;
				for(long c = 0; c < ncpu; c++)
				{
					long freq = maxFreq[static_cast<size_t>(c)];
					if(freq == globalMax)
					{
						primeCores.push_back(static_cast<int>(c));
					}
				}
				if(primeCores.empty()) return t;

				//2-tier all-performance SoCs (e.g. Snapdragon 8 Elite: 2x4.32 GHz + 6x3.53 GHz) have only
				//two frequency tiers, no little cores, and primeCount <= 2 with a wide second tier.
				int primeCount = static_cast<int>(primeCores.size());
				bool twoTierAllPerf = (distinctFreqs.size() == 2) && (globalMin >= 2500000L || (primeCount <= 2 && (validCount - primeCount) >= 4));
				for(long c = 0; c < ncpu; c++)
				{
					long freq = maxFreq[static_cast<size_t>(c)];
					if(freq > 0 && freq < globalMax && (twoTierAllPerf || freq > globalMin))
					{
						workerPoolCores.push_back(static_cast<int>(c));
					}
				}

				CPU_ZERO(&t.primeSet);
				CPU_ZERO(&t.bigWorkerSet);
				CPU_ZERO(&t.vu1WorkerSet);
				CPU_ZERO(&t.gsWorkerSet);

				if(primeCores.size() >= 2 && !workerPoolCores.empty())
				{
					//Dual-Prime SoCs (e.g. Snapdragon 8 Elite: cpu6..7 @ 4.32 GHz sharing L2, cpu0..5 @ 3.53 GHz):
					//pair EePrime and Vu1Worker on the two shared-L2 Prime cores while moving GS + BigWorker
					//onto the wide second tier so they never preempt EE/VU1.
					CPU_SET(primeCores[0], &t.primeSet);
					CPU_SET(primeCores[1], &t.vu1WorkerSet);
					for(int c : workerPoolCores)
					{
						CPU_SET(c, &t.bigWorkerSet);
					}
					if(primeCores.size() >= 3)
					{
						for(size_t i = 2; i < primeCores.size(); i++)
						{
							CPU_SET(primeCores[i], &t.gsWorkerSet);
						}
					}
					else
					{
						t.gsWorkerSet = t.bigWorkerSet;
					}
				}
				else if(workerPoolCores.size() >= 2)
				{
					//3-tier 1-Prime SoCs (e.g. 1 Prime + 4 Big + 3 Little): split VU1 and GS across big-core halves.
					for(int c : primeCores)
					{
						CPU_SET(c, &t.primeSet);
					}
					for(int c : workerPoolCores)
					{
						CPU_SET(c, &t.bigWorkerSet);
					}
					size_t mid = workerPoolCores.size() / 2;
					for(size_t i = 0; i < mid; i++)
					{
						CPU_SET(workerPoolCores[i], &t.vu1WorkerSet);
					}
					for(size_t i = mid; i < workerPoolCores.size(); i++)
					{
						CPU_SET(workerPoolCores[i], &t.gsWorkerSet);
					}
				}
				else
				{
					//Classic 2-tier (e.g. 4 Big + 4 Little): keep all work on top-tier performance cores.
					for(int c : primeCores)
					{
						CPU_SET(c, &t.bigWorkerSet);
					}
					if(primeCores.size() >= 3)
					{
						CPU_SET(primeCores[0], &t.primeSet);
						CPU_SET(primeCores[1], &t.vu1WorkerSet);
						for(size_t i = 2; i < primeCores.size(); i++)
						{
							CPU_SET(primeCores[i], &t.gsWorkerSet);
						}
					}
					else
					{
						t.primeSet = t.bigWorkerSet;
						t.vu1WorkerSet = t.bigWorkerSet;
						t.gsWorkerSet = t.bigWorkerSet;
					}
				}
				t.active = true;
				return t;
			}

			//Homogeneous Linux / SteamOS (e.g. single-CCX Ryzen Z1/Z2): stay within L3 cache domain
			//and pick one logical sibling per physical core, avoiding CPU 0 for background workers.
			std::vector<int> domainCpus;
			{
				FILE* f = fopen("/sys/devices/system/cpu/cpu0/cache/index3/shared_cpu_list", "r");
				if(f)
				{
					char buf[256] = {};
					if(fgets(buf, sizeof(buf), f))
					{
						Detail::ParseCpuList(buf, ncpu, domainCpus);
					}
					fclose(f);
				}
			}
			if(domainCpus.empty())
			{
				for(long c = 0; c < ncpu; c++)
				{
					domainCpus.push_back(static_cast<int>(c));
				}
			}

			std::vector<int> physCpus;
			std::vector<int> seenCoreIds;
			for(int c : domainCpus)
			{
				char path[128];
				snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/core_id", c);
				int coreId = Detail::ReadSysfsInt(path, c);
				if(std::find(seenCoreIds.begin(), seenCoreIds.end(), coreId) == seenCoreIds.end())
				{
					seenCoreIds.push_back(coreId);
					physCpus.push_back(c);
				}
			}
			if(physCpus.size() < 3) return t;

			size_t base = (physCpus.size() >= 4) ? 1 : 0;
			CPU_SET(physCpus[base], &t.primeSet);
			CPU_SET(physCpus[(base + 1) < physCpus.size() ? (base + 1) : base], &t.vu1WorkerSet);
			CPU_SET(physCpus[(base + 2) < physCpus.size() ? (base + 2) : (physCpus.size() - 1)], &t.gsWorkerSet);
			for(size_t i = base; i < physCpus.size(); i++)
			{
				CPU_SET(physCpus[i], &t.bigWorkerSet);
			}
			t.active = true;
			return t;
		}();

		if(!topo.active) return;
		const cpu_set_t& mask = (role == Role::EePrime)     ? topo.primeSet
		                        : (role == Role::Vu1Worker) ? topo.vu1WorkerSet
		                        : (role == Role::GsWorker)  ? topo.gsWorkerSet
		                                                    : topo.bigWorkerSet;
		sched_setaffinity(0, sizeof(cpu_set_t), &mask);
#elif defined(_WIN32)
		struct WinTopology
		{
			using FnGetCpuSets = BOOL(WINAPI*)(PSYSTEM_CPU_SET_INFORMATION, ULONG, PULONG, HANDLE, ULONG);
			using FnSetThreadCpuSets = BOOL(WINAPI*)(HANDLE, const ULONG*, ULONG);

			bool active = false;
			FnSetThreadCpuSets setThreadCpuSets = nullptr;
			std::vector<ULONG> primeIds;
			std::vector<ULONG> vu1Ids;
			std::vector<ULONG> gsIds;
			std::vector<ULONG> bigIds;
		};
		static const WinTopology topo = []() {
			WinTopology wt;
			HMODULE k32 = GetModuleHandleA("kernel32.dll");
			if(!k32) return wt;
			auto getCpuSets = reinterpret_cast<WinTopology::FnGetCpuSets>(GetProcAddress(k32, "GetSystemCpuSetInformation"));
			wt.setThreadCpuSets = reinterpret_cast<WinTopology::FnSetThreadCpuSets>(GetProcAddress(k32, "SetThreadSelectedCpuSets"));
			if(!getCpuSets || !wt.setThreadCpuSets) return wt;

			ULONG reqLen = 0;
			getCpuSets(nullptr, 0, &reqLen, GetCurrentProcess(), 0);
			if(reqLen == 0) return wt;
			std::vector<uint8_t> buf(reqLen);
			if(!getCpuSets(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buf.data()), reqLen, &reqLen, GetCurrentProcess(), 0))
			{
				return wt;
			}

			struct CpuInfo
			{
				ULONG id;
				BYTE eff;
				BYTE coreIndex;
				BYTE llcIndex;
				BYTE lpIndex;
			};
			std::vector<CpuInfo> cpus;
			BYTE maxEff = 0;
			for(ULONG off = 0; off + sizeof(SYSTEM_CPU_SET_INFORMATION) <= reqLen;)
			{
				const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buf.data() + off);
				if(info->Size == 0) break;
				if(info->Type == CpuSetInformation)
				{
					cpus.push_back({
					    info->CpuSet.Id,
					    info->CpuSet.EfficiencyClass,
					    info->CpuSet.CoreIndex,
					    info->CpuSet.LastLevelCacheIndex,
					    info->CpuSet.LogicalProcessorIndex,
					});
					if(info->CpuSet.EfficiencyClass > maxEff)
					{
						maxEff = info->CpuSet.EfficiencyClass;
					}
				}
				off += info->Size;
			}
			if(cpus.size() < 4) return wt;

			//Keep to first L3 cache domain containing max-efficiency cores, one SMT thread per core.
			BYTE chosenLlc = cpus[0].llcIndex;
			for(const auto& c : cpus)
			{
				if(c.eff == maxEff)
				{
					chosenLlc = c.llcIndex;
					break;
				}
			}

			std::vector<CpuInfo> phys;
			std::vector<BYTE> seenCores;
			for(const auto& c : cpus)
			{
				if(c.llcIndex != chosenLlc || c.eff != maxEff) continue;
				if(std::find(seenCores.begin(), seenCores.end(), c.coreIndex) == seenCores.end())
				{
					seenCores.push_back(c.coreIndex);
					phys.push_back(c);
				}
			}
			if(phys.size() < 3) return wt;

			//Skip logical processor 0 when enough P-cores exist to avoid OS/DPC noise.
			size_t startIdx = (phys.size() >= 4 && phys[0].lpIndex == 0) ? 1 : 0;
			if(phys.size() - startIdx < 3) startIdx = 0;

			wt.primeIds.push_back(phys[startIdx].id);
			wt.vu1Ids.push_back(phys[startIdx + 1].id);
			wt.gsIds.push_back(phys[startIdx + 2].id);
			for(size_t i = startIdx; i < phys.size(); i++)
			{
				wt.bigIds.push_back(phys[i].id);
			}
			wt.active = true;
			return wt;
		}();

		if(!topo.active || !topo.setThreadCpuSets) return;
		const std::vector<ULONG>& ids = (role == Role::EePrime)     ? topo.primeIds
		                                : (role == Role::Vu1Worker) ? topo.vu1Ids
		                                : (role == Role::GsWorker)  ? topo.gsIds
		                                                            : topo.bigIds;
		if(!ids.empty())
		{
			topo.setThreadCpuSets(GetCurrentThread(), ids.data(), static_cast<ULONG>(ids.size()));
		}
#else
		(void)role;
#endif
	}
}
