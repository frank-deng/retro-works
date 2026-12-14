import asyncio
import sys
from . import Logger


class ReaderWrapper(Logger):
    def __init__(self,reader):
        self.reader=reader

    def __getattr__(self,name):
        return getattr(self.reader,name)

    async def read(self,n=-1):
        return await self.reader.read(n)


class WriterWrapper(Logger):
    def __init__(self,writer):
        self.writer=writer

    def __getattr__(self,name):
        return getattr(self.writer,name)

    def write(self,chunk):
        self.writer.write(chunk)

    async def drain(self):
        await self.writer.drain()

    def close(self):
        self.writer.close()


class TCPServer(Logger):
    __server=None
    CLOSE_TIMEOUT=5
    def __init__(self,port,*,host='0.0.0.0',max_conn=None):
        self.__port=port
        self.__host=host
        self.__max_conn=max_conn
        self.__conn=set()
        self.__tasks=set()
        self.__lock=asyncio.Lock()
        self.__wait_close=asyncio.Event()

    async def __aenter__(self):
        reuse_port=True
        if 'win32'==sys.platform:
            reuse_port=None
        self.__server=await asyncio.start_server(self.__handler,
            host=self.__host,port=self.__port,
            reuse_address=True,reuse_port=reuse_port)
        return self

    async def __aexit__(self,exc_type,exc_val,exc_tb):
        if self.__server is not None:
            self.__server.close()
        # 锁内只取快照，关闭动作在锁外执行，避免与 __close_conn 抢锁
        async with self.__lock:
            self.__max_conn=0
            conns=list(self.__conn)
            tasks=[task for task in self.__tasks \
                if task is not asyncio.current_task()]
        wait_tasks=[]
        if self.__server is not None:
            wait_tasks.append(self.__server.wait_closed())
        for conn in conns:
            conn.close()
            wait_tasks.append(conn.wait_closed())
        await asyncio.gather(*wait_tasks,return_exceptions=True)
        # 给 handler 一个宽限期走完收尾逻辑（如 POP3 的 DELE 落库），
        # 仍未结束的才取消
        if tasks:
            _,pending=await asyncio.wait(tasks,timeout=self.CLOSE_TIMEOUT)
            for task in pending:
                task.cancel()
            await asyncio.gather(*tasks,return_exceptions=True)

    async def __close_conn(self,writer):
        try:
            writer.close()
            await asyncio.wait_for(writer.wait_closed(),
                                   timeout=self.CLOSE_TIMEOUT)
        except (ConnectionResetError,BrokenPipeError):
            pass
        except asyncio.TimeoutError:
            self.logger.warning('Close timed-out connection by force')
            writer.transport.abort()
        except Exception as e:
            self.logger.error(e,exc_info=True)
        finally:
            async with self.__lock:
                self.__conn.discard(writer)
                self.__tasks.discard(asyncio.current_task())

    async def __handler(self,reader,writer):
        async with self.__lock:
            self.__tasks.add(asyncio.current_task())
        try:
            async with self.__lock:
                if self.__max_conn is None or len(self.__conn)<self.__max_conn:
                    self.__conn.add(writer)
                else:
                    return
            await self.handler(reader,writer)
        except (ConnectionResetError,BrokenPipeError,asyncio.TimeoutError) as e:
            self.logger.debug(e,exc_info=True)
        except Exception as e:
            self.logger.error(e,exc_info=True)
        finally:
            await self.__close_conn(writer)

    async def handler(self,reader,writer):
        pass


class SingleUserConnManager(Logger):
    def __init__(self):
        self.__active_users_lock=asyncio.Lock()
        self.__active_users={}

    @staticmethod
    def __get_writer_id(writer):
        addr=writer.get_extra_info('peername')
        return f"{addr[0]}:{addr[1]}"

    async def login(self,username,writer):
        if username is None or writer is None:
            return
        writer_orig=None
        async with self.__active_users_lock:
            if username in self.__active_users:
                writer_orig=self.__active_users[username]
            self.__active_users[username]=writer
        if writer_orig is not None:
            self.logger.debug(f'{username} has existing conn {self.__class__.__get_writer_id(writer_orig)}')
            writer_orig.close()
            await writer_orig.wait_closed()
            self.logger.debug(f'{username} existing conn closed')

    async def logout(self,username,writer):
        if username is None or writer is None:
            return
        async with self.__active_users_lock:
            if username not in self.__active_users:
                return
            writer_del=self.__active_users[username]
            id_curr=self.__class__.__get_writer_id(writer)
            id_del=self.__class__.__get_writer_id(writer_del)
            if id_curr==id_del:
                del self.__active_users[username]
                self.logger.debug(f'Deleted {username} {id_curr}')
            else:
                self.logger.debug(f'{username} not deleted {id_del}!={id_curr}')

