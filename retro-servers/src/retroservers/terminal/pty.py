import asyncio
import contextlib
import os
import pty
import fcntl
import termios
import struct
import signal
from ..util import Logger


class ProcessHandler(Logger):
    def __init__(self,reader,writer,*,buf_size=4096,cwd=None):
        self._proc=None
        self._master_fd=None
        self._slave_fd=None
        self._pty_reader=None
        self._tasks=None
        self._buf_size=buf_size
        self._reader,self._writer=reader,writer
        self._loop=asyncio.get_running_loop()
        self._queue=asyncio.Queue()
        self._cwd=cwd
        self._pid=None

    async def __aenter__(self):
        try:
            self._master_fd,self._slave_fd=pty.openpty()
            await self.create_subprocess_exec(self._master_fd,self._slave_fd)
            os.close(self._slave_fd)
            os.set_blocking(self._master_fd,False)
            self._tasks=(
                asyncio.create_task(self._pty_to_tcp()),
                asyncio.create_task(self._tcp_to_pty())
            )
        except Exception as e:
            await self._cleanup()
            raise
        return self

    async def __aexit__(self,exc_type,exc_val,exc_tb):
        try:
            if self._tasks is not None:
                await asyncio.wait(self._tasks,return_when=asyncio.FIRST_COMPLETED)
        except asyncio.CancelledError:
            pass
        finally:
            await self._cleanup()

    def _fd_ready(self):
        try:
            data=os.read(self._master_fd,self._buf_size)
            if not data:
                self._loop.call_soon(self._queue.put_nowait,b"")
                return
            self._queue.put_nowait(data)
        except (OSError,asyncio.CancelledError):
            self._queue.put_nowait(b"")

    async def _pty_to_tcp(self):
        self._loop.add_reader(self._master_fd,self._fd_ready)
        try:
            while True:
                data=await self._queue.get()
                if not data:
                    break
                self._writer.write(data)
                await self._writer.drain()
        except (ConnectionResetError,asyncio.CancelledError):
            pass
        except Exception as e:
            self.logger.error(e,exc_info=True)
        finally:
            self._loop.remove_reader(self._master_fd)

    async def _write_fd(self,data):
        n=None
        while data:
            try:
                n=os.write(self._master_fd,data)
                data=data[n:]
            except BlockingIOError:
                self.logger.debug(f'Partial data written {n}/{len(data)}')
                await asyncio.sleep(0.01)

    async def _tcp_to_pty(self):
        try:
            while True:
                data=await self._reader.read(self._buf_size)
                if not data:
                    break
                await self._write_fd(data)
        except (ConnectionResetError,OSError,asyncio.CancelledError):
            pass
        except Exception as e:
            self.logger.error(e,exc_info=True)

    async def _cleanup(self):
        try:
            if self._tasks is not None:
                for task in self._tasks:
                    if not task.done():
                        task.cancel()
                await asyncio.gather(*self._tasks,return_exceptions=True)
        except Exception as e:
            self.logger.error(e,exc_info=True)
        finally:
            self._close_fd(self._master_fd)
            self._master_fd=None

    def _close_fd(self,fd):
        try:
            if fd is not None:
                os.close(fd)
        except Exception as e:
            self.logger.error(e,exc_info=True)

    async def create_subprocess_exec(self,slave_fd):
        pass


class TermuxHandler(ProcessHandler):
    def __init__(self,reader,writer,config,cwd=None):
        super().__init__(reader,writer,
                         buf_size=config.get('buf_size',4096),cwd=cwd)
        self._username=config['username']
        self._shell=config.get('shell','bash')
        self._term=config.get('term','ansi')
        self._rows=config.get('rows',24)
        self._columns=config.get('columns',80)

    async def create_subprocess_exec(self,master_fd,slave_fd):
        env={
            'USER':self._username,
            'SHELL':self._shell,
            'TERM':self._term,
        }
        fcntl.ioctl(slave_fd,termios.TIOCSWINSZ,struct.pack('HHHH',
                    self._rows,self._columns,0,0))
        pid=os.fork()
        if pid==0:
            os.close(master_fd)
            os.setsid()
            os.close(os.open(os.ttyname(slave_fd),os.O_RDWR))
            os.dup2(slave_fd,0)
            os.dup2(slave_fd,1)
            os.dup2(slave_fd,2)
            os.close(slave_fd)
            for key,value in env.items():
                os.environ[key]=value
            cwd=self._cwd or os.environ.get('HOME',None)
            if cwd is not None:
                os.chdir(cwd)
            os.execl(self._shell,self._shell)
            os._exit(1)
        self._pid=pid


class CommandHandler(ProcessHandler):
    def __init__(self,reader,writer,argv,*,cwd=None,buf_size=4096,
                 stdin_data=None,env=None):
        super().__init__(reader,writer,buf_size=buf_size,cwd=cwd)
        self._argv=list(argv)
        self._stdin_data=stdin_data
        self._env=dict(env) if env else None
        self._stdin_wfd=None
        self._feed_task=None
        self.returncode=None

    async def __aenter__(self):
        await super().__aenter__()
        if self._stdin_wfd is not None:
            self._feed_task=asyncio.create_task(self._feed_stdin())
        return self

    async def create_subprocess_exec(self,master_fd,slave_fd):
        rfd=wfd=None
        if self._stdin_data is not None:
            rfd,wfd=os.pipe()
        pid=os.fork()
        if pid==0:
            os.close(master_fd)
            os.setsid()
            os.close(os.open(os.ttyname(slave_fd),os.O_RDWR))
            if rfd is not None:
                os.close(wfd)
                os.dup2(rfd,0)
                os.close(rfd)
            else:
                os.dup2(slave_fd,0)
            os.dup2(slave_fd,1)
            os.dup2(slave_fd,2)
            os.close(slave_fd)
            if self._cwd:
                os.chdir(self._cwd)
            if self._env is not None:
                os.execvpe(self._argv[0],self._argv,
                           {**os.environ,**self._env})
            else:
                os.execvp(self._argv[0],self._argv)
            os._exit(1)
        self._pid=pid
        if rfd is not None:
            os.close(rfd)
            os.set_blocking(wfd,False)
            self._stdin_wfd=wfd

    async def _feed_stdin(self):
        wfd=self._stdin_wfd
        self._stdin_wfd=None
        data=memoryview(self._stdin_data)
        loop=asyncio.get_running_loop()
        try:
            while data:
                fut=loop.create_future()
                def _writable():
                    if not fut.done():
                        fut.set_result(None)
                loop.add_writer(wfd,_writable)
                try:
                    await fut
                finally:
                    loop.remove_writer(wfd)
                try:
                    n=os.write(wfd,data)
                except BlockingIOError:
                    continue
                except OSError:
                    break
                data=data[n:]
        finally:
            try:
                os.close(wfd)
            except OSError:
                pass

    async def __aexit__(self,exc_type,exc_val,exc_tb):
        try:
            await super().__aexit__(exc_type,exc_val,exc_tb)
        finally:
            if self._feed_task is not None:
                if not self._feed_task.done():
                    self._feed_task.cancel()
                with contextlib.suppress(asyncio.CancelledError):
                    await self._feed_task
                self._feed_task=None
            if self._stdin_wfd is not None:
                try:
                    os.close(self._stdin_wfd)
                except OSError:
                    pass
                self._stdin_wfd=None
        await self._reap()

    async def _reap(self):
        if self._pid is None:
            return
        for _ in range(20):
            try:
                pid,st=os.waitpid(self._pid,os.WNOHANG)
            except ChildProcessError:
                self._pid=None
                return
            if pid:
                break
            await asyncio.sleep(0.05)
        else:
            try:
                os.kill(self._pid,signal.SIGKILL)
            except OSError:
                pass
            _,st=os.waitpid(self._pid,0)
        self.returncode=os.waitstatus_to_exitcode(st)
        self._pid=None
