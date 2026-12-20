import { StrictMode } from 'react';
import { createRoot } from 'react-dom/client';
import './styles/tokens.generated.css';
import './styles/global.css';
import { AppShell } from './components/AppShell';

const rootElement = document.getElementById('root');
if (rootElement) {
  createRoot(rootElement).render(
    <StrictMode>
      <AppShell />
    </StrictMode>,
  );
}
