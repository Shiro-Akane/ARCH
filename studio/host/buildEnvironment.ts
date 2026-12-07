/** Tool identities come from the site's fixed Host entry. CMake's cache must
 * agree with them before the Host runs either program. */
import {availableParallelism} from 'node:os';
import path from 'node:path';

export interface SiteBuildTools {
  cmake: string;
  ninja: string;
  maxJobs?: number;
  memoryPerJobMiB?: number;
}

function positive(value: number | undefined) {
  return typeof value === 'number' && Number.isSafeInteger(value) && value > 0;
}

export function validateSiteBuildTools(tools: SiteBuildTools) {
  if (process.platform !== 'linux' || !tools || ![tools.cmake, tools.ninja].every(
    name => typeof name === 'string' && path.isAbsolute(name) && !name.includes('\0'))) {
    throw new Error('Site builds require absolute Linux CMake and Ninja paths.');
  }
  if ((tools.maxJobs !== undefined && (!positive(tools.maxJobs) || tools.maxJobs > 28)) ||
      (tools.memoryPerJobMiB !== undefined && !positive(tools.memoryPerJobMiB)) ||
      ((tools.maxJobs ?? 1) > 1 && tools.memoryPerJobMiB === undefined)) {
    throw new Error('Parallel site builds need a positive, measured memory budget per job and a job limit up to 28.');
  }
}

/** The fixed site entry loads its compiler modules before starting the Host.
 * Pass the paths used by those tools, without forwarding unrelated user settings. */
export function siteBuildEnvironment(): NodeJS.ProcessEnv {
  const env: NodeJS.ProcessEnv = {HOME: process.env.HOME, LANG: 'C.UTF-8', LC_ALL: 'C'};
  for (const [name, value] of Object.entries(process.env)) {
    if (/^(?:PATH|TMPDIR|LD_LIBRARY_PATH|LIBRARY_PATH|CPATH|C_INCLUDE_PATH|CPLUS_INCLUDE_PATH|COMPILER_PATH|GCC_EXEC_PREFIX|CMAKE_PREFIX_PATH|CUDA_VISIBLE_DEVICES|PKG_CONFIG_(?:PATH|LIBDIR|SYSROOT_DIR)|HDF5_[A-Z0-9_]+|CRAY_[A-Z0-9_]+|PE_[A-Z0-9_]+)$/.test(name)) {
      env[name] = value;
    }
  }
  return env;
}

export function siteBuildParallelism(tools: SiteBuildTools, env = process.env,
  memoryMiB = Math.floor(process.availableMemory() / 1048576), cpus = availableParallelism()) {
  validateSiteBuildTools(tools);
  function limit(key: string) {
    if (env[key] === undefined) return Infinity;
    const value = Number(env[key]);
    if (!positive(value)) throw new Error('Invalid Slurm resource limit: ' + key);
    return value;
  }
  const cpuGrant = limit('SLURM_CPUS_PER_TASK');
  const jobs = Math.min(tools.maxJobs ?? 1, cpus, cpuGrant);
  if (tools.memoryPerJobMiB === undefined) return jobs;
  const perCpu = limit('SLURM_MEM_PER_CPU');
  // Slurm uses zero for all memory on the allocated node.
  const nodeMiB = env.SLURM_MEM_PER_NODE === '0' ? Infinity : limit('SLURM_MEM_PER_NODE');
  const available = Math.min(memoryMiB, nodeMiB, perCpu * Math.min(cpus, cpuGrant));
  const count = Math.min(jobs, Math.floor(available / tools.memoryPerJobMiB));
  if (count < 1) throw new Error('Available or allocated memory is below the measured budget for one compile job.');
  return count;
}
