import asyncio
import collections
import os
import signal
import platform
from .util import Logger


def _expand(value):
    # TOML strings never go through a shell: expand ~ and $VAR ourselves.
    return os.path.expandvars(os.path.expanduser(str(value)))


class SubprocessServerInstance(Logger):
    """Supervises one external process (start, log, restart, stop)."""

    def __init__(self, config):
        self._name = config['name']
        self._cmd = _expand(config['command'])
        self._args = [_expand(a) for a in config.get('args', [])]
        self._cwd = _expand(config.get('cwd', '~'))
        self._env = {**os.environ,
                     **{k: _expand(v) for k, v in config.get('env', {}).items()}}
        self._restart = config.get('restart', 'on-failure')   # never|on-failure|always
        self._restart_limit = config.get('restart_limit', 5)
        self._backoff_max = config.get('backoff_max', 30)
        self._stop_timeout = config.get('stop_timeout', 5)
        self._start_timeout = config.get('start_timeout', 10)
        self._ready_check = config.get('ready_check')
        self._ready_host = '127.0.0.1'
        self._ready_port = None
        if self._ready_check:
            host, _, port = self._ready_check.rpartition(':')
            self._ready_host = host or '127.0.0.1'
            self._ready_port = int(port)
        self._ready_pattern = config.get('ready_pattern')
        self._tail = collections.deque(maxlen=20)
        self._proc = None
        self._task = None
        self._pump_task = None
        self._closing = False
        self._ready = None

    def _probe(self):
        return asyncio.open_connection(self._ready_host, self._ready_port)

    async def _preflight(self):
        # If the ready_check port is already taken, refuse to start and say so
        # clearly instead of killing whatever is listening there.
        if self._ready_port is None:
            return
        try:
            _, writer = await asyncio.wait_for(self._probe(), 1)
        except Exception:
            return                        # port is free, go ahead
        writer.close()
        raise RuntimeError(f'{self._ready_host}:{self._ready_port} is already in use '
                           f'(stop the running instance first, e.g. '
                           f'~/.config/opendesk-dns/dns-ctl.sh stop)')

    async def _spawn(self):
        self._ready = asyncio.Event()
        self._proc = await asyncio.create_subprocess_exec(
            self._cmd, *self._args,
            cwd=self._cwd, env=self._env,
            stdin=asyncio.subprocess.DEVNULL,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.STDOUT,
            start_new_session=True,       # pgid == pid, so the group can be killed
            limit=1 << 20)

    async def _pump(self, proc):
        while True:
            try:
                line = await proc.stdout.readline()
            except asyncio.CancelledError:
                break
            except ValueError:
                self.logger.warning(f'[{self._name}] overlong output line dropped')
                break
            except Exception as e:
                self.logger.error(f'[{self._name}] read error: {e}')
                break
            if not line:
                break
            text = line.decode('utf-8', 'replace').rstrip()
            self._tail.append(text)
            self.logger.info(f'[{self._name}] {text}')
            if self._ready_pattern and self._ready_pattern in text:
                self._ready.set()

    async def _wait_ready(self, proc):
        if self._ready_pattern is None and self._ready_port is None:
            return True
        loop = asyncio.get_running_loop()
        deadline = loop.time() + self._start_timeout
        while loop.time() < deadline and not self._closing:
            if self._ready.is_set():
                return True
            if self._ready_port is not None and proc.returncode is None:
                try:
                    _, writer = await asyncio.wait_for(self._probe(), 1)
                    writer.close()
                    return True
                except Exception:
                    pass
            if proc.returncode is not None:
                return False
            await asyncio.sleep(0.1)
        return False

    async def _supervise(self):
        backoff = 1
        failures = 0
        while not self._closing:
            try:
                await self._preflight()
                await self._spawn()
            except asyncio.CancelledError:
                raise
            except Exception as e:
                self.logger.error(f'[{self._name}] failed to start: {e}')
                failures += 1
                if failures > self._restart_limit:
                    self.logger.error(f'[{self._name}] giving up after {failures} attempts')
                    return
                await asyncio.sleep(backoff)
                backoff = min(backoff * 2, self._backoff_max)
                continue
            failures = 0
            proc = self._proc
            self._pump_task = asyncio.create_task(self._pump(proc))
            try:
                ready = await self._wait_ready(proc)
            except asyncio.CancelledError:
                raise
            if not ready and not self._closing and proc.returncode is None:
                self.logger.warning(f'[{self._name}] not ready within '
                                    f'{self._start_timeout}s, keep running')
            rc = await proc.wait()
            await asyncio.gather(self._pump_task, return_exceptions=True)
            self._pump_task = None
            self._proc = None
            if self._closing:
                return
            self.logger.warning(f'[{self._name}] exited with rc={rc}, '
                                f'last output: {list(self._tail)[-5:]}')
            if self._restart == 'never' or \
               (self._restart == 'on-failure' and rc == 0):
                return
            await asyncio.sleep(backoff)
            backoff = min(backoff * 2, self._backoff_max)

    async def _stop_current(self):
        proc = self._proc
        if proc is None or proc.returncode is not None:
            return
        try:
            os.killpg(proc.pid, signal.SIGTERM)
        except ProcessLookupError:
            return
        try:
            await asyncio.wait_for(proc.wait(), self._stop_timeout)
        except asyncio.TimeoutError:
            self.logger.warning(f'[{self._name}] SIGTERM timeout, sending SIGKILL')
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            await proc.wait()             # reap, leave no zombie behind

    async def __aenter__(self):
        if platform.system() == 'Windows':
            raise RuntimeError('SubprocessServer is not supported on Windows')
        self._closing = False
        self._task = asyncio.create_task(self._supervise())
        await asyncio.sleep(0)            # give the supervisor a chance to start
        return self

    async def __aexit__(self, exc_type, exc_val, exc_tb):
        self._closing = True
        tasks = [t for t in (self._task, self._pump_task) if t is not None]
        for task in tasks:
            if not task.done():
                task.cancel()
        await self._stop_current()
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)
        self._task = None
        self._pump_task = None


class SubprocessServer(Logger):
    """Runs the processes listed in [[SubprocessServer.servers]].

    Started in list order, stopped in reverse order.
    """

    def __init__(self, config):
        section = config.get(self.__class__.__name__, {})
        self._instances = [SubprocessServerInstance(c)
                           for c in section.get('servers', [])]
        if not self._instances:
            self.logger.warning('No servers configured in [[SubprocessServer.servers]]')

    async def __aenter__(self):
        # Never raise here: ServiceManager drops the module (without calling
        # __aexit__) when __aenter__ fails, which would leak already started
        # child processes.
        for i, instance in enumerate(self._instances):
            try:
                await instance.__aenter__()
            except Exception as e:
                self.logger.error(e, exc_info=True)
                self._instances[i] = None
        return self

    async def __aexit__(self, exc_type, exc_val, exc_tb):
        for instance in reversed(self._instances):
            if instance is None:
                continue
            try:
                await instance.__aexit__(exc_type, exc_val, exc_tb)
            except Exception as e:
                self.logger.error(e, exc_info=True)
