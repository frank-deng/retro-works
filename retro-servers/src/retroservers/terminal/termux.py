import hashlib
from ..util.iconv import IConvWrapper
from .common import TelnetServer,DialinServer
from .pty import TermuxHandler


class TermuxSessionMixin:
    def __init__(self,config):
        self._config=config[self.__class__.__name__]
        super().__init__(self._config)

    async def on_session(self,reader,writer,username,password):
        if username!=self._config['username'] or \
            hashlib.sha256(password.encode()).hexdigest()!=self._config['password']:
            return False
        readerIconv,writerIconv=IConvWrapper(reader,writer,
            self._config.get('client_encoding',None),
            self._config.get('server_encoding','utf-8'))
        async with TermuxHandler(readerIconv,writerIconv,self._config):
            pass
        return True


class TelnetServerTermux(TermuxSessionMixin,TelnetServer):
    pass


class DialinServerTermux(TermuxSessionMixin,DialinServer):
    pass
