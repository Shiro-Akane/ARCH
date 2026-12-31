import { createContext, useContext } from 'react';
import type { InitReference } from '../data/plotVolume';

export const Reference = createContext<{
    pin?: InitReference;
    save: (frame?: InitReference) => void;
}>({ save: () => {} });

export function useVolumeReference() {
    return useContext(Reference);
}
